/*
 * test_wave25e.c — Verification suite for Wave-25E:
 *   1. Lazy dedup dispatch of objc_bridge_emit.h helpers (String/Data/URL/Array/
 *      Dictionary/Error/NSNumber + all 6 escaping closure <-> ObjC block adapters).
 *   2. Full UIKit subclass custom init() / init(frame:) / init(style:reuseIdentifier:)
 *      bodies (Bool/Int/Double/CGFloat/String/enum/struct/optional ivars + UIKit
 *      property setters like translatesAutoresizingMaskIntoConstraints = false,
 *      backgroundColor = .clear, tag, alpha, clipsToBounds, accessibilityIdentifier).
 *   3. @objc delegate methods (direct IMP + Swift-convention thunks with String/Int
 *      params), @IBOutlet weak ivars (real property_list_t metadata), and @IBAction
 *      stubs (0, 1, 2 args) with exact ObjC selector & type-encoding metadata.
 *
 * Modes:
 *   --mode unit                 Structural ABI checks, dedup checks, bounds checks.
 *   --mode ios-sim --out <obj>  Emit W25EMod.o (iOS Simulator arm64).
 *   --mode macos-rt --out <obj> Emit W25EMacMod.o (macOS arm64).
 */
#include "codegen_abi.h"
#include "codegen_objc.h"
#include <stdint.h>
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

static int sym_is_private_ext(const MeBuilder *m, const char *name) {
    int idx = find_sym(m, name);
    return idx >= 0 && m->syms[idx].sec_idx >= 0 && m->syms[idx].is_private_ext;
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

static void emit_wvd_off(CgObjcCtx *ctx, const char *cls_name, const char *ivar_name,
                         CgObjcIvarKind kind, const char *objc_cls, int reg) {
    char wvd[CG_SYM_CAP];
    CgObjcIvarSpec tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.name = ivar_name;
    tmp.kind = kind;
    tmp.objc_class_name = objc_cls;
    cg_objc_format_ivar_wvd_typed(ctx, cls_name, &tmp, wvd, sizeof(wvd));
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    me_emit_adrp(m, t, reg, wvd);
    me_emit_ldr_pageoff64(m, t, reg, reg, wvd);
}

/* @IBAction callback incrementing tapCount ivar (Int) by user_ctx delta. */
static void cb_ibaction_inc_tap(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                                const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym;
    int64_t delta = (int64_t)(uintptr_t)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    emit_wvd_off(ctx, cls->name, "tapCount", CGOBJC_IVAR_INT, NULL, 8);
    me_emit_u32(m, t, 0xF8686809u); /* ldr x9, [x0, x8] */
    me_emit_mov_imm64(m, t, 10, (uint64_t)delta);
    me_emit_u32(m, t, 0x8B0A0129u); /* add x9, x9, x10 */
    me_emit_u32(m, t, 0xF8286809u); /* str x9, [x0, x8] */
    me_emit_u32(m, t, 0xD65F03C0u); /* ret */
}

/* Direct @objc delegate callback: - (BOOL)textFieldShouldReturn:(id)textField; -> YES */
static void cb_delegate_should_return(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                                      const char *cls_meta_sym, void *user_ctx) {
    (void)cls; (void)cls_meta_sym; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    me_emit_u32(m, t, me_movz_w(0, 1u));
    me_emit_u32(m, t, 0xD65F03C0u); /* ret */
}

/* Swift-convention @objc delegate callback: func sectionTitle(section: Int, prefix: String) -> String
 * Entry: x20=self, x0=section (Int), x1=prefix.w0, x2=prefix.w1 (borrowed).
 * Returns owned prefix copy + records section in self.tapCount (tests Int+String non-clobber!). */
static void cb_delegate_section_title(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                                      const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    cg_objc_emit_prologue(ctx, 48);
    me_emit_u32(m, t, me_str_x_imm(1, 31, 0)); /* prefix.w0 */
    me_emit_u32(m, t, me_str_x_imm(2, 31, 8)); /* prefix.w1 */
    emit_wvd_off(ctx, cls->name, "tapCount", CGOBJC_IVAR_INT, NULL, 8);
    me_emit_u32(m, t, 0xF8286A80u); /* str x0, [x20, x8] */
    me_emit_u32(m, t, me_mov_x(0, 2));
    me_emit_bl(m, t, "_swift_bridgeObjectRetain");
    me_emit_u32(m, t, me_ldr_x_imm(0, 31, 0));
    me_emit_u32(m, t, me_ldr_x_imm(1, 31, 8));
    cg_objc_emit_epilogue(ctx, 48);
}

/* Simple 16-byte struct payload for CGOBJC_IVAR_STRUCT_VAL */
typedef struct {
    int64_t x;
    int64_t y;
} W25ESizePair;

static bool emit_all_bridge_helpers(CgObjcCtx *ob, char out_syms[OB_COUNT][CG_SYM_CAP],
                                    char out_blk[3][OB_COMPLETION_COUNT][CG_SYM_CAP]) {
    for (int i = 0; i < OB_COUNT; i++) {
        ObOp op = (ObOp)i;
        if (!cg_objc_ensure_bridge_helper(ob, op, out_syms[i], CG_SYM_CAP)) return false;
    }
    ObOp blk_ops[3] = { OB_BLOCK_TO_OBJC, OB_BLOCK_FROM_OBJC, OB_BLOCK_INVOKE };
    for (int bi = 0; bi < 3; bi++) {
        for (int si = 0; si < OB_COMPLETION_COUNT; si++) {
            if (!cg_objc_ensure_block_helper(ob, blk_ops[bi], (ObCompletion)si,
                                             out_blk[bi][si], CG_SYM_CAP)) {
                return false;
            }
        }
    }
    return true;
}

static bool emit_wave25e_module(const char *mod_name, bool ios_mode, const char *out_path,
                                CgModule *out_mod, CgObjcCtx *out_ob) {
    CgModule *mod = out_mod ? out_mod : (CgModule *)calloc(1, sizeof(CgModule));
    CgObjcCtx *ob = out_ob ? out_ob : (CgObjcCtx *)calloc(1, sizeof(CgObjcCtx));
    CgObjcClassSpec *card = (CgObjcClassSpec *)calloc(1, sizeof(CgObjcClassSpec));
    CgObjcClassSpec *cell = (CgObjcClassSpec *)calloc(1, sizeof(CgObjcClassSpec));
    CgObjcClassSpec *plain = (CgObjcClassSpec *)calloc(1, sizeof(CgObjcClassSpec));
    bool ok = false;
    if (!mod || !ob || !card || !cell || !plain) goto cleanup;

    cg_mod_init(mod, mod_name);
    cg_objc_init(ob, mod);

    /* 1. Lazily emit ALL objc_bridge_emit helpers (deduped, private_extern). */
    char (*bs)[CG_SYM_CAP] = calloc(OB_COUNT, CG_SYM_CAP);
    char (*blks)[OB_COMPLETION_COUNT][CG_SYM_CAP] = calloc(3, sizeof(*blks));
    if (!bs || !blks) { free(bs); free(blks); goto cleanup; }
    bool br_ok = emit_all_bridge_helpers(ob, bs, blks);
    free(bs);
    free(blks);
    if (!br_ok) goto cleanup;

    /* 2. Emit W25ECardView (UIView on iOS Sim, NSObject on macOS) with:
     *    - Bool, Int, Double, CGFloat, String, String?, ENUM_INT, OPT_ENUM_INT,
     *      STRUCT_VAL (16B), OPT_INT, OPT_BOOL, CGPoint, CGRect, IBOutlet weak ivar!
     *    - Full init(frame:) body assigning every ivar kind + simple UIKit property setters!
     *    - IBAction stubs (0, 1, 2 args) + explicit_sel + @objc delegate methods! */
    card->name = "W25ECardView";
    card->super_name = ios_mode ? "UIView" : "NSObject";
    card->is_public = true;
    card->use_cxx_destruct = true;
    card->emit_objc_store_strong = true;
    card->emit_swift_typed_syms = true;
    card->emit_swift_vtable = true;

    W25ESizePair default_pair = { 1, 2 };
    W25ESizePair init_pair    = { 111, 222 };

    card->ivars[0]  = (CgObjcIvarSpec){ .name = "isActive",   .kind = CGOBJC_IVAR_BOOL,         .is_var = true, .default_int = 0, .emit_objc_property = true };
    card->ivars[1]  = (CgObjcIvarSpec){ .name = "tapCount",   .kind = CGOBJC_IVAR_INT,          .is_var = true, .default_int = 0, .emit_objc_property = true };
    card->ivars[2]  = (CgObjcIvarSpec){ .name = "score",      .kind = CGOBJC_IVAR_DOUBLE,       .is_var = true, .default_double = 0.0, .emit_objc_property = true };
    card->ivars[3]  = (CgObjcIvarSpec){ .name = "cornerRad",  .kind = CGOBJC_IVAR_CGFLOAT,      .is_var = true, .default_double = 0.0, .emit_objc_property = true };
    card->ivars[4]  = (CgObjcIvarSpec){ .name = "heading",    .kind = CGOBJC_IVAR_SWIFT_STR,    .is_var = true, .default_str = "init-default", .emit_objc_property = true };
    card->ivars[5]  = (CgObjcIvarSpec){ .name = "subtitle",   .kind = CGOBJC_IVAR_OPT_SWIFT_STR,.is_var = true, .default_is_nil = true, .emit_objc_property = true };
    card->ivars[6]  = (CgObjcIvarSpec){ .name = "styleMode",  .kind = CGOBJC_IVAR_ENUM_INT,     .is_var = true, .default_int = 0, .emit_objc_property = true };
    card->ivars[7]  = (CgObjcIvarSpec){ .name = "optMode",    .kind = CGOBJC_IVAR_OPT_ENUM_INT, .is_var = true, .default_is_nil = true };
    card->ivars[8]  = (CgObjcIvarSpec){ .name = "pair",       .kind = CGOBJC_IVAR_STRUCT_VAL,   .is_var = true, .struct_size = sizeof(W25ESizePair), .struct_align = 8 };
    memcpy(card->ivars[8].default_bytes, &default_pair, sizeof(default_pair));
    card->ivars[9]  = (CgObjcIvarSpec){ .name = "optBadge",   .kind = CGOBJC_IVAR_OPT_INT,      .is_var = true, .default_is_nil = true };
    card->ivars[10] = (CgObjcIvarSpec){ .name = "optFlag",    .kind = CGOBJC_IVAR_OPT_BOOL,     .is_var = true, .default_is_nil = true, .emit_objc_property = true };
    card->ivars[11] = (CgObjcIvarSpec){ .name = "anchor",     .kind = CGOBJC_IVAR_CGPOINT,      .is_var = true, .default_geom = { 0, 0, 0, 0 }, .emit_objc_property = true };
    card->ivars[12] = (CgObjcIvarSpec){ .name = "innerRect",  .kind = CGOBJC_IVAR_CGRECT,       .is_var = true, .default_geom = { 0, 0, 0, 0 }, .emit_objc_property = true };
    card->nivars = 13;

    /* @IBOutlet weak var titleLabel: UILabel! (NSObject on macOS) */
    if (!cg_objc_spec_add_iboutlet_weak(card, "titleLabel", ios_mode ? "UILabel" : "NSObject")) goto cleanup;
    if (!cg_objc_spec_add_iboutlet_weak(card, "actionBtn",  ios_mode ? "UIButton" : "NSObject")) goto cleanup;

    /* ObjC delegate protocol declaration */
    cg_objc_spec_add_objc_protocol(card, ios_mode ? "UITextFieldDelegate" : "NSObjectProtocol");

    /* init[0]: override init(frame: CGRect) with full body stmts! */
    CgObjcInitDesc *fi = &card->inits[0];
    fi->kind = ios_mode ? CGOBJC_INIT_FRAME : CGOBJC_INIT_CUSTOM;
    fi->is_override = ios_mode;
    fi->is_public = true;
    fi->emit_objc_thunk = true;
    fi->super_init_kind = ios_mode ? CGOBJC_SUPER_INIT_FRAME : CGOBJC_SUPER_INIT_PLAIN;
    /* Phase 1: assign stored ivars before super.init */
    cg_objc_init_set_ivar_bool(fi, true, 0, true);
    cg_objc_init_set_ivar_int(fi, true, 1, 7);
    cg_objc_init_set_ivar_double(fi, true, 2, 3.25);
    cg_objc_init_set_ivar_double(fi, true, 3, 12.5);
    cg_objc_init_set_ivar_int(fi, true, 6, 2); /* enum raw value 2 */
    cg_objc_init_set_ivar_int(fi, true, 7, 5); /* opt enum = .some(5) */
    cg_objc_init_set_ivar_struct(fi, true, 8, &init_pair, sizeof(init_pair));
    cg_objc_init_set_ivar_int(fi, true, 9, 99); /* optBadge = .some(99) */
    cg_objc_init_set_ivar_bool(fi, true, 10, true); /* optFlag = .some(true) */
    cg_objc_init_set_ivar_geom(fi, true, 11, 10.0, 20.0, 0.0, 0.0);
    cg_objc_init_set_ivar_geom(fi, true, 12, 1.0, 2.0, 30.0, 40.0);
    /* Phase 2: ARC String ivar swaps + UIKit property setters! */
    cg_objc_init_set_ivar_string(fi, false, 4, "Wave25E Ready");
    cg_objc_init_set_ivar_string(fi, false, 5, "Full Init Body");
    if (ios_mode) {
        cg_objc_init_set_prop_bool(fi, "setTranslatesAutoresizingMaskIntoConstraints:", false);
        cg_objc_init_set_prop_clear_bg(fi);
        cg_objc_init_set_prop_int(fi, "setTag:", 42);
        cg_objc_init_set_prop_double(fi, "setAlpha:", 0.75);
        cg_objc_init_set_prop_bool(fi, "setClipsToBounds:", true);
        cg_objc_init_set_prop_string(fi, "setAccessibilityIdentifier:", "w25e-card");
    }

    /* init[1]: required init?(coder:) fatalError */
    card->inits[1].kind = CGOBJC_INIT_CODER;
    card->inits[1].is_failable = true;
    card->inits[1].is_public = true;
    card->inits[1].is_fatal_error = true;
    card->inits[1].emit_objc_thunk = true;
    card->ninits = 2;

    /* @IBAction methods (0, 1, 2 args) + @IBAction pure no-op stub! */
    if (!cg_objc_spec_add_ibaction(card, "handleTap", 0, cb_ibaction_inc_tap, (void *)(uintptr_t)1)) goto cleanup;
    if (!cg_objc_spec_add_ibaction(card, "handleButtonTap:", 1, cb_ibaction_inc_tap, (void *)(uintptr_t)10)) goto cleanup;
    if (!cg_objc_spec_add_ibaction(card, "handleTouch:forEvent:", 2, NULL, NULL)) goto cleanup;

    /* @objc delegate methods:
     *   1) direct IMP: - (BOOL)textFieldShouldReturn:(id)textField
     *   2) Swift-convention thunk with Int + String args & String return (tests non-clobber!) */
    CgObjcValKind tf_params[1] = { CGOBJC_VAL_OBJC_OBJ };
    if (!cg_objc_spec_add_objc_delegate_method(card, "textFieldShouldReturn:",
                                               tf_params, 1, CGOBJC_VAL_BOOL,
                                               true, cb_delegate_should_return, NULL)) goto cleanup;
    CgObjcValKind sec_params[2] = { CGOBJC_VAL_INT, CGOBJC_VAL_SWIFT_STR };
    if (!cg_objc_spec_add_objc_delegate_method(card, "sectionTitleForIndex:prefix:",
                                               sec_params, 2, CGOBJC_VAL_SWIFT_STR,
                                               false, cb_delegate_section_title, NULL)) goto cleanup;
    /* Method with explicit_sel override */
    card->inst_methods[card->ninst_methods++] = (CgObjcMethodDesc){
        .sel_name = "rawStub",
        .explicit_sel = "customPing:count:",
        .params = { CGOBJC_VAL_OBJC_OBJ, CGOBJC_VAL_INT },
        .nparams = 2,
        .ret_kind = CGOBJC_VAL_VOID,
        .is_direct_imp = true,
        .is_ibaction = true,
    };

    char card_meta[CG_SYM_CAP], card_ma[CG_SYM_CAP], card_mn[CG_SYM_CAP];
    if (!cg_objc_emit_class_ex(ob, card, card_meta, sizeof(card_meta),
                               card_ma, sizeof(card_ma), card_mn, sizeof(card_mn))) {
        goto cleanup;
    }

    /* 3. Emit W25ERowCell (UITableViewCell on iOS Sim, NSObject on macOS) with
     *    override init(style:reuseIdentifier:) + full body stmts! */
    cell->name = "W25ERowCell";
    cell->super_name = ios_mode ? "UITableViewCell" : "NSObject";
    cell->is_public = true;
    cell->use_cxx_destruct = true;
    cell->emit_objc_store_strong = true;
    cell->emit_swift_typed_syms = true;
    cell->ivars[0] = (CgObjcIvarSpec){ .name = "highlighted", .kind = CGOBJC_IVAR_BOOL, .is_var = true, .default_int = 0, .emit_objc_property = true };
    cell->ivars[1] = (CgObjcIvarSpec){ .name = "rowNum",      .kind = CGOBJC_IVAR_INT,  .is_var = true, .default_int = 0, .emit_objc_property = true };
    cell->ivars[2] = (CgObjcIvarSpec){ .name = "cellTitle",   .kind = CGOBJC_IVAR_SWIFT_STR, .is_var = true, .default_str = "empty", .emit_objc_property = true };
    cell->ivars[3] = (CgObjcIvarSpec){ .name = "rowKind",     .kind = CGOBJC_IVAR_ENUM_INT, .is_var = true, .default_int = 0, .emit_objc_property = true };
    cell->nivars = 4;

    if (ios_mode) {
        CgObjcInitDesc *si = &cell->inits[0];
        si->kind = CGOBJC_INIT_STYLE_REUSE_ID;
        si->is_override = true;
        si->is_public = true;
        si->emit_objc_thunk = true;
        cg_objc_init_set_ivar_bool(si, true, 0, true);
        cg_objc_init_set_ivar_int(si, true, 1, 55);
        cg_objc_init_set_ivar_int(si, true, 3, 3);
        cg_objc_init_set_ivar_string(si, false, 2, "RowCellInit");
        cg_objc_init_set_prop_bool(si, "setTranslatesAutoresizingMaskIntoConstraints:", false);
        cg_objc_init_set_prop_clear_bg(si);
        cg_objc_init_set_prop_int(si, "setTag:", 88);
    } else {
        CgObjcInitDesc *si = &cell->inits[0];
        si->kind = CGOBJC_INIT_CUSTOM;
        si->is_public = true;
        si->emit_objc_thunk = true;
        si->super_init_kind = CGOBJC_SUPER_INIT_PLAIN;
        cg_objc_init_set_ivar_bool(si, true, 0, true);
        cg_objc_init_set_ivar_int(si, true, 1, 55);
        cg_objc_init_set_ivar_int(si, true, 3, 3);
        cg_objc_init_set_ivar_string(si, false, 2, "RowCellInit");
    }
    cell->ninits = 1;
    if (!cg_objc_emit_class_ex(ob, cell, NULL, 0, NULL, 0, NULL, 0)) goto cleanup;

    /* 4. Emit W25EPlainObj (NSObject) testing custom init() + nil reset + IBOutlet weak. */
    plain->name = "W25EPlainObj";
    plain->super_name = "NSObject";
    plain->is_public = true;
    plain->use_cxx_destruct = true;
    plain->emit_swift_typed_syms = true;
    plain->ivars[0] = (CgObjcIvarSpec){ .name = "optNote", .kind = CGOBJC_IVAR_OPT_SWIFT_STR, .is_var = true, .default_str = "will-clear", .emit_objc_property = true };
    plain->ivars[1] = (CgObjcIvarSpec){ .name = "enabled", .kind = CGOBJC_IVAR_BOOL, .is_var = true, .default_int = 0, .emit_objc_property = true };
    plain->nivars = 2;
    if (!cg_objc_spec_add_iboutlet_weak(plain, "ownerRef", "NSObject")) goto cleanup;
    CgObjcInitDesc *pi = &plain->inits[0];
    pi->kind = CGOBJC_INIT_CUSTOM;
    pi->is_public = true;
    pi->emit_objc_thunk = true;
    pi->super_init_kind = CGOBJC_SUPER_INIT_PLAIN;
    cg_objc_init_set_ivar_bool(pi, true, 1, true);
    cg_objc_init_set_ivar_nil(pi, false, 0); /* Phase-2 releases default "will-clear" and stores nil! */
    plain->ninits = 1;
    if (!cg_objc_emit_class_ex(ob, plain, NULL, 0, NULL, 0, NULL, 0)) goto cleanup;

    if (out_path) {
        if (!cg_mod_write_obj(mod, out_path, ios_mode ? CG_PLAT_IOS_SIM : CG_PLAT_MACOS)) goto cleanup;
    }
    ok = true;

cleanup:
    free(plain);
    free(cell);
    free(card);
    if (!out_mod) { cg_mod_free(mod); free(mod); }
    if (!out_ob)  { free(ob); }
    return ok;
}

static int run_unit_tests(void) {
    CgModule *mod = (CgModule *)calloc(1, sizeof(CgModule));
    CgObjcCtx *ob = (CgObjcCtx *)calloc(1, sizeof(CgObjcCtx));
    check(mod && ob, "alloc test module/ctx");
    check(emit_wave25e_module("W25EMod", true, NULL, mod, ob), "emit W25EMod succeeds");

    /* 1. Verify lazy dedup bridge dispatch emitted ALL ops as private_extern ONCE. */
    size_t nsyms_before = mod->me.nsyms;
    char sym[CG_SYM_CAP], sym2[CG_SYM_CAP];
    for (int i = 0; i < OB_COUNT; i++) {
        check(cg_objc_ensure_bridge_helper(ob, (ObOp)i, sym, sizeof(sym)), "dedup re-ensure succeeds");
        check(sym_is_private_ext(&mod->me, sym), "bridge helper is private_extern");
    }
    for (int si = 0; si < OB_COMPLETION_COUNT; si++) {
        check(cg_objc_ensure_block_helper(ob, OB_BLOCK_TO_OBJC, (ObCompletion)si, sym, sizeof(sym)), "block to_objc dedup");
        check(cg_objc_ensure_block_helper(ob, OB_BLOCK_FROM_OBJC, (ObCompletion)si, sym2, sizeof(sym2)), "block from_objc dedup");
        check(sym_is_private_ext(&mod->me, sym) && sym_is_private_ext(&mod->me, sym2), "block helpers private_extern");
        check(cg_objc_ensure_block_helper(ob, OB_BLOCK_INVOKE, (ObCompletion)si, sym, sizeof(sym)), "block invoke dedup");
        check(sym_is_private_ext(&mod->me, sym), "block invoke private_extern");
    }
    check(mod->me.nsyms == nsyms_before, "lazy dedup added 0 duplicate symbols");

    /* Verify key bridge helper symbols exist */
    check(find_sym(&mod->me, "___rapid_ob_W25EMod_string_to_objc") >= 0, "string_to_objc emitted");
    check(find_sym(&mod->me, "___rapid_ob_W25EMod_string_from_objc") >= 0, "string_from_objc emitted");
    check(find_sym(&mod->me, "___rapid_ob_W25EMod_data_to_objc") >= 0, "data_to_objc emitted");
    check(find_sym(&mod->me, "___rapid_ob_W25EMod_url_to_objc") >= 0, "url_to_objc emitted");
    check(find_sym(&mod->me, "___rapid_ob_W25EMod_array_int_to_objc") >= 0, "array_int_to_objc emitted");
    check(find_sym(&mod->me, "___rapid_ob_W25EMod_dictionary_string_to_objc") >= 0, "dictionary_string_to_objc emitted");
    check(find_sym(&mod->me, "___rapid_ob_W25EMod_error_to_objc") >= 0, "error_to_objc emitted");
    check(find_sym(&mod->me, "___rapid_ob_W25EMod_block_to_objc_result") >= 0, "block_to_objc_result emitted");
    check(find_sym(&mod->me, "___rapid_ob_W25EMod_block_from_objc_void") >= 0, "block_from_objc_void emitted");
    check(find_sym(&mod->me, "___rapid_ob_W25EMod_block_invoke_bool_void") >= 0, "block_invoke_bool_void emitted");

    /* 2. Verify UIKit subclass init(frame:) & init(style:reuseIdentifier:) selectors & body calls. */
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "initWithFrame:"), "sel initWithFrame:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "initWithStyle:reuseIdentifier:"), "sel initWithStyle:reuseIdentifier:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "setTranslatesAutoresizingMaskIntoConstraints:"), "sel setTranslatesAutoresizingMaskIntoConstraints:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "setBackgroundColor:"), "sel setBackgroundColor:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "clearColor"), "sel clearColor");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "setTag:"), "sel setTag:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "setAlpha:"), "sel setAlpha:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "setClipsToBounds:"), "sel setClipsToBounds:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "setAccessibilityIdentifier:"), "sel setAccessibilityIdentifier:");

    /* Verify property getters/setters route through dedup bridge helpers! */
    check(func_calls_sym(&mod->me, "_$s7W25EMod0A9ECardViewC7headingObjcG",
                         "___rapid_ob_W25EMod_string_to_objc"),
          "heading ObjC getter calls dedup string_to_objc");
    check(func_calls_sym(&mod->me, "_$s7W25EMod0A9ECardViewC7headingObjcS",
                         "___rapid_ob_W25EMod_string_from_objc"),
          "heading ObjC setter calls dedup string_from_objc");

    /* Verify UITableViewCell init(style:reuseIdentifier:) bridges reuseIdentifier via dedup helpers. */
    const char *cell_cfc = "_$s7W25EMod0A8ERowCellC5style15reuseIdentifierACSo20UITableViewCellStyleV_SSSgtcfc";
    const char *cell_to  = "_$s7W25EMod0A8ERowCellC5style15reuseIdentifierACSo20UITableViewCellStyleV_SSSgtcfcTo";
    check(find_sym(&mod->me, cell_cfc) >= 0, "RowCell init(style:reuseIdentifier:) cfc emitted");
    check(find_sym(&mod->me, cell_to) >= 0, "RowCell init(style:reuseIdentifier:) cfcTo emitted");
    check(func_calls_sym(&mod->me, cell_cfc, "_objc_msgSendSuper2"), "RowCell cfc calls objc_msgSendSuper2");
    check(func_calls_sym(&mod->me, cell_cfc, "___rapid_ob_W25EMod_string_to_objc"), "RowCell cfc bridges reuseId via dedup helper");
    check(func_calls_sym(&mod->me, cell_to, "___rapid_ob_W25EMod_string_from_objc"), "RowCell cfcTo bridges NSString via dedup helper");

    /* 3. Verify @IBOutlet weak properties, @IBAction selectors, and @objc delegate metadata. */
    check(sec_contains_cstr(&mod->me, "__TEXT", "__cstring", "T@\"UILabel\",W,N,VtitleLabel"), "IBOutlet titleLabel weak property attrs");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__cstring", "T@\"UIButton\",W,N,VactionBtn"), "IBOutlet actionBtn weak property attrs");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "handleTap"), "IBAction sel handleTap");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "handleButtonTap:"), "IBAction sel handleButtonTap:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "handleTouch:forEvent:"), "IBAction sel handleTouch:forEvent:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "textFieldShouldReturn:"), "delegate sel textFieldShouldReturn:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "sectionTitleForIndex:prefix:"), "delegate sel sectionTitleForIndex:prefix:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "customPing:count:"), "explicit_sel customPing:count:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__cstring", "v32@0:8@16@24"), "IBAction 2-arg encoding");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__cstring", "B24@0:8@16"), "delegate BOOL encoding");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__cstring", "@32@0:8q16@24"), "delegate Int+String->String encoding");

    /* Check auto-derived encodings directly */
    char enc[64];
    CgObjcMethodDesc md = { .nparams = 0, .ret_kind = CGOBJC_VAL_VOID };
    cg_objc_derive_method_type_enc(&md, enc, sizeof(enc));
    check(strcmp(enc, "v16@0:8") == 0, "derived void() encoding");
    md.nparams = 2; md.params[0] = CGOBJC_VAL_INT; md.params[1] = CGOBJC_VAL_SWIFT_STR; md.ret_kind = CGOBJC_VAL_SWIFT_STR;
    cg_objc_derive_method_type_enc(&md, enc, sizeof(enc));
    check(strcmp(enc, "@32@0:8q16@24") == 0, "derived (Int,String)->String encoding");

    /* Check property_list_t emitted */
    check(find_sym(&mod->me, "__PROPERTIES__TtC7W25EMod12W25ECardView") >= 0, "CardView property_list_t emitted");

    /* 4. Bounds / error handling checks */
    check(!cg_objc_ensure_bridge_helper(NULL, OB_STRING_TO_OBJC, NULL, 0), "NULL ctx rejected");
    check(!cg_objc_ensure_bridge_helper(ob, OB_COUNT, NULL, 0), "OB_COUNT rejected");
    check(!cg_objc_ensure_block_helper(ob, OB_STRING_TO_OBJC, OB_COMPLETION_VOID, NULL, 0), "non-block op rejected");
    check(!cg_objc_ensure_block_helper(ob, OB_BLOCK_TO_OBJC, OB_COMPLETION_COUNT, NULL, 0), "OB_COMPLETION_COUNT rejected");
    CgObjcInitDesc bad_id;
    memset(&bad_id, 0, sizeof(bad_id));
    uint8_t big[65] = {0};
    check(!cg_objc_init_set_ivar_struct(&bad_id, true, 0, big, 65), "struct >64B rejected");
    check(!cg_objc_init_set_ivar_struct(&bad_id, true, 0, big, 0), "struct 0B rejected");
    check(!cg_objc_spec_add_ibaction(NULL, "tap", 0, NULL, NULL), "NULL spec ibaction rejected");

    check(cg_mod_write_obj(mod, "/tmp/w25e_unit_ios.o", CG_PLAT_IOS_SIM), "write /tmp/w25e_unit_ios.o");
    cg_mod_free(mod);
    free(mod);
    free(ob);
    printf("WAVE25E_UNIT_SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    const char *mode = "unit";
    const char *out_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) mode = argv[++i];
        else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) out_path = argv[++i];
    }
    if (strcmp(mode, "unit") == 0) return run_unit_tests();
    if (strcmp(mode, "ios-sim") == 0 && out_path) {
        if (!emit_wave25e_module("W25EMod", true, out_path, NULL, NULL)) {
            fprintf(stderr, "ios-sim emit failed\n");
            return 1;
        }
        printf("EMIT_IOS_SIM_OK: %s\n", out_path);
        return 0;
    }
    if (strcmp(mode, "macos-rt") == 0 && out_path) {
        if (!emit_wave25e_module("W25EMacMod", false, out_path, NULL, NULL)) {
            fprintf(stderr, "macos-rt emit failed\n");
            return 1;
        }
        printf("EMIT_MACOS_RT_OK: %s\n", out_path);
        return 0;
    }
    fprintf(stderr, "usage: %s --mode [unit|ios-sim|macos-rt] [--out path]\n", argv[0]);
    return 2;
}
