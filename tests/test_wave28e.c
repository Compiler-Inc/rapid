/*
 * test_wave28e.c — Verification suite for Wave-28E:
 *   1. Full UIViewController / UIView / UITableViewCell / UICollectionViewCell / NSObject
 *      subclass emission: init(frame:), init?(coder:), init(style:reuseIdentifier:),
 *      init(nibName:bundle:), viewDidLoad, viewWillAppear:, layoutSubviews,
 *      prepareForReuse, drawRect: (exact arm64 CGRect HFA & BOOL super-chaining).
 *   2. @objc selectors (6 GP args, BOOL return masking), protocol conformances
 *      (UITableViewDataSource / UITableViewDelegate), NSTimer & target-action callbacks,
 *      and NSString/NSArray/NSDictionary/NSNumber/NSData/NSURL/NSDate/NSUUID bridging parity.
 *   3. ARC safety on ObjC ivars: strong, weak (real weakIvarLayout), copy (mutable copy
 *      isolation), and .cxx_destruct reverse-order destruction with nil-clearing.
 *
 * Modes:
 *   --mode unit                 Structural ABI checks, symbols, weakIvarLayout, reverse dtor.
 *   --mode ios-sim --out <obj>  Emit W28EMod.o (iOS Simulator arm64).
 *   --mode macos-rt --out <obj> Emit W28EMacMod.o (macOS arm64).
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

/* Returns first relocation offset referencing `target_sym` within `fn_sym`, or (uint32_t)-1. */
static uint32_t func_first_reloc_off(const MeBuilder *m, const char *fn_sym, const char *target_sym) {
    int fidx = find_sym(m, fn_sym);
    int tidx = find_sym(m, target_sym);
    if (fidx < 0 || tidx < 0) return (uint32_t)-1;
    const MeSym *fs = &m->syms[fidx];
    if (fs->sec_idx < 0) return (uint32_t)-1;
    const MeSec *sec = &m->secs[fs->sec_idx];
    size_t start = fs->sec_off;
    size_t end = sec->len;
    for (size_t i = 0; i < m->nsyms; i++) {
        if (m->syms[i].sec_idx == fs->sec_idx && m->syms[i].sec_off > start && m->syms[i].sec_off < end) {
            end = m->syms[i].sec_off;
        }
    }
    uint32_t best = (uint32_t)-1;
    for (size_t r = 0; r < sec->nrels; r++) {
        const struct relocation_info *ri = &sec->rels[r];
        if ((uint32_t)ri->r_address >= start && (uint32_t)ri->r_address < end &&
            ri->r_symbolnum == (uint32_t)tidx && (uint32_t)ri->r_address < best) {
            best = (uint32_t)ri->r_address;
        }
    }
    return best;
}

static uint64_t read_sym_u64(const MeBuilder *m, const char *sym, size_t off) {
    int idx = find_sym(m, sym);
    if (idx < 0) return 0;
    const MeSym *s = &m->syms[idx];
    if (s->sec_idx < 0) return 0;
    const MeSec *sec = &m->secs[s->sec_idx];
    if (s->sec_off + off + 8 > sec->len) return 0;
    uint64_t v = 0;
    memcpy(&v, sec->data + s->sec_off + off, 8);
    return v;
}

static int sym_reloc_at_points_to_prefix(const MeBuilder *m, const char *sym, size_t off, const char *prefix) {
    int idx = find_sym(m, sym);
    if (idx < 0) return 0;
    const MeSym *s = &m->syms[idx];
    if (s->sec_idx < 0) return 0;
    const MeSec *sec = &m->secs[s->sec_idx];
    uint32_t addr = (uint32_t)(s->sec_off + off);
    for (size_t r = 0; r < sec->nrels; r++) {
        const struct relocation_info *ri = &sec->rels[r];
        if ((uint32_t)ri->r_address == addr && ri->r_symbolnum < m->nsyms) {
            const char *nm = m->syms[ri->r_symbolnum].name;
            if (nm && strncmp(nm, prefix, strlen(prefix)) == 0) return 1;
        }
    }
    return 0;
}

/* ---- Codegen callbacks used by both iOS Sim & macOS runtime modules ---- */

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

static void emit_store_ivar_int(CgObjcCtx *ctx, int self_reg, const char *cls_name,
                                const char *ivar_name, int val_reg) {
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    emit_wvd_off(ctx, cls_name, ivar_name, CGOBJC_IVAR_INT, NULL, 8);
    me_emit_u32(m, t, 0xF8286800u | ((uint32_t)self_reg << 5) | (uint32_t)val_reg);
}

static void emit_load_ivar_int(CgObjcCtx *ctx, int self_reg, const char *cls_name,
                               const char *ivar_name, int dst_reg) {
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    emit_wvd_off(ctx, cls_name, ivar_name, CGOBJC_IVAR_INT, NULL, 8);
    me_emit_u32(m, t, 0xF8686800u | ((uint32_t)self_reg << 5) | (uint32_t)dst_reg);
}

static void emit_inc_ivar_int(CgObjcCtx *ctx, int self_reg, const char *cls_name,
                              const char *ivar_name, int64_t delta) {
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    emit_wvd_off(ctx, cls_name, ivar_name, CGOBJC_IVAR_INT, NULL, 8);
    me_emit_u32(m, t, 0xF8686809u | ((uint32_t)self_reg << 5));
    me_emit_mov_imm64(m, t, 10, (uint64_t)delta);
    me_emit_u32(m, t, 0x8B0A0129u); /* add x9, x9, x10 */
    me_emit_u32(m, t, 0xF8286809u | ((uint32_t)self_reg << 5));
}

/* Base-class lifecycle methods on macOS mock base so super chaining executes live! */
static void cb_base_view_did_load(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                                  const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym; (void)user_ctx;
    emit_inc_ivar_int(ctx, 0, cls->name, "superMask", 1);
    me_emit_u32(&ctx->mod->me, ctx->mod->secs.text, 0xD65F03C0u);
}

static void cb_base_view_will_appear(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                                     const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    /* Record animated flag in lastAnim + bit 2 in superMask */
    emit_wvd_off(ctx, cls->name, "lastAnim", CGOBJC_IVAR_INT, NULL, 8);
    me_emit_u32(m, t, 0x92400049u); /* and x9, x2, #1 */
    me_emit_u32(m, t, 0xF8286809u);
    emit_inc_ivar_int(ctx, 0, cls->name, "superMask", 2);
    me_emit_u32(m, t, 0xD65F03C0u);
}

static void cb_base_layout_subviews(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                                    const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym; (void)user_ctx;
    emit_inc_ivar_int(ctx, 0, cls->name, "superMask", 4);
    me_emit_u32(&ctx->mod->me, ctx->mod->secs.text, 0xD65F03C0u);
}

static void cb_base_prepare_for_reuse(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                                      const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym; (void)user_ctx;
    emit_inc_ivar_int(ctx, 0, cls->name, "superMask", 8);
    me_emit_u32(&ctx->mod->me, ctx->mod->secs.text, 0xD65F03C0u);
}

static void cb_base_draw_rect(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                              const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    char wvd[CG_SYM_CAP];
    CgObjcIvarSpec tmp = { .name = "lastRect", .kind = CGOBJC_IVAR_CGRECT };
    cg_objc_format_ivar_wvd_typed(ctx, cls->name, &tmp, wvd, sizeof(wvd));
    me_emit_adrp(m, t, 8, wvd);
    me_emit_ldr_pageoff64(m, t, 8, 8, wvd);
    for (int g = 0; g < 4; g++) {
        me_emit_u32(m, t, 0xFC286800u | (uint32_t)g); /* str d<g>, [x0, x8] */
        if (g < 3) me_emit_u32(m, t, me_add_imm(8, 8, 8));
    }
    emit_inc_ivar_int(ctx, 0, cls->name, "superMask", 16);
    me_emit_u32(m, t, 0xD65F03C0u);
}

static void cb_base_init_frame(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                               const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    /* Direct IMP: x0=self, d0..d3=rect */
    char wvd[CG_SYM_CAP];
    CgObjcIvarSpec tmp = { .name = "lastRect", .kind = CGOBJC_IVAR_CGRECT };
    cg_objc_format_ivar_wvd_typed(ctx, cls->name, &tmp, wvd, sizeof(wvd));
    me_emit_adrp(m, t, 8, wvd);
    me_emit_ldr_pageoff64(m, t, 8, 8, wvd);
    for (int g = 0; g < 4; g++) {
        me_emit_u32(m, t, 0xFC286800u | (uint32_t)g);
        if (g < 3) me_emit_u32(m, t, me_add_imm(8, 8, 8));
    }
    emit_inc_ivar_int(ctx, 0, cls->name, "superMask", 32);
    me_emit_u32(m, t, 0xD65F03C0u); /* returns self in x0 */
}

static void cb_base_init_nib(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                             const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym; (void)user_ctx;
    emit_inc_ivar_int(ctx, 0, cls->name, "superMask", 64);
    me_emit_u32(&ctx->mod->me, ctx->mod->secs.text, 0xD65F03C0u);
}

static void cb_base_init_style(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                               const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym; (void)user_ctx;
    me_emit_mov_imm64(&ctx->mod->me, ctx->mod->secs.text, 9, 2);
    emit_store_ivar_int(ctx, 0, cls->name, "lastAnim", 9);
    emit_inc_ivar_int(ctx, 0, cls->name, "superMask", 128);
    me_emit_u32(&ctx->mod->me, ctx->mod->secs.text, 0xD65F03C0u);
}

static void cb_base_init_coder(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                               const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym; (void)user_ctx;
    emit_inc_ivar_int(ctx, 0, cls->name, "superMask", 256);
    me_emit_u32(&ctx->mod->me, ctx->mod->secs.text, 0xD65F03C0u);
}

/* Subclass override after-super callbacks (x20 = self; for bool: w0=animated; for cgrect: d0..d3=rect). */
static void cb_sub_after_void(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                              const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym;
    int64_t bit = (int64_t)(uintptr_t)user_ctx;
    emit_inc_ivar_int(ctx, 20, cls->name, "subMask", bit);
}

static void cb_sub_after_bool(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                              const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    emit_wvd_off(ctx, cls->name, "subAnim", CGOBJC_IVAR_INT, NULL, 8);
    me_emit_u32(m, t, 0xF8286A80u); /* str x0, [x20, x8] */
    emit_inc_ivar_int(ctx, 20, cls->name, "subMask", 2);
}

static void cb_sub_after_cgrect(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                                const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    char wvd[CG_SYM_CAP];
    CgObjcIvarSpec tmp = { .name = "subRect", .kind = CGOBJC_IVAR_CGRECT };
    cg_objc_format_ivar_wvd_typed(ctx, cls->name, &tmp, wvd, sizeof(wvd));
    me_emit_adrp(m, t, 8, wvd);
    me_emit_ldr_pageoff64(m, t, 8, 8, wvd);
    for (int g = 0; g < 4; g++) {
        me_emit_u32(m, t, 0xFC286A80u | (uint32_t)g); /* str d<g>, [x20, x8] */
        if (g < 3) me_emit_u32(m, t, me_add_imm(8, 8, 8));
    }
    emit_inc_ivar_int(ctx, 20, cls->name, "subMask", 16);
}

/* Timer callback: - (void)onTimerTick:(NSTimer *)timer; increments timerTicks by 1. */
static void cb_timer_tick(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                          const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym; (void)user_ctx;
    emit_inc_ivar_int(ctx, 0, cls->name, "timerTicks", 1);
    me_emit_u32(&ctx->mod->me, ctx->mod->secs.text, 0xD65F03C0u);
}

/* Start a one-shot timer on self via cg_objc_emit_scheduled_timer. */
static void cb_start_timer(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                           const char *cls_meta_sym, void *user_ctx) {
    (void)cls; (void)cls_meta_sym; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    cg_objc_emit_prologue(ctx, 32);
    me_emit_u32(m, t, me_mov_x(19, 0));
    cg_objc_emit_scheduled_timer(ctx, 0.005, 19, "onTimerTick:", -1, false);
    cg_objc_emit_autorelease_return(ctx);
    cg_objc_emit_epilogue(ctx, 32);
}

/* Swift-convention 6-GP-arg method returning sum of all 6 Int args: x0+x1+x2+x3+x4+x5 */
static void cb_sum6_swift(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                          const char *cls_meta_sym, void *user_ctx) {
    (void)cls; (void)cls_meta_sym; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    me_emit_u32(m, t, 0x8B010000u); /* add x0, x0, x1 */
    me_emit_u32(m, t, 0x8B020000u); /* add x0, x0, x2 */
    me_emit_u32(m, t, 0x8B030000u); /* add x0, x0, x3 */
    me_emit_u32(m, t, 0x8B040000u); /* add x0, x0, x4 */
    me_emit_u32(m, t, 0x8B050000u); /* add x0, x0, x5 */
    me_emit_u32(m, t, 0xD65F03C0u); /* ret */
}

/* Swift-convention method returning raw integer (e.g. 0x100 or 0x101) to test BOOL masking. */
static void cb_dirty_bool_swift(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                                const char *cls_meta_sym, void *user_ctx) {
    (void)cls; (void)cls_meta_sym; (void)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    /* x0 is caller Int; add 0x100 so bit 8 is dirty while bit 0 holds parity. */
    me_emit_mov_imm64(m, t, 9, 0x100u);
    me_emit_u32(m, t, 0x8B090000u);
    me_emit_u32(m, t, 0xD65F03C0u);
}

/* UITableViewDataSource-style direct callback: numberOfRowsInSection: -> self.rowCount */
static void cb_num_rows(CgObjcCtx *ctx, const CgObjcClassDesc *cls,
                        const char *cls_meta_sym, void *user_ctx) {
    (void)cls_meta_sym; (void)user_ctx;
    emit_load_ivar_int(ctx, 0, cls->name, "rowCount", 0);
    me_emit_u32(&ctx->mod->me, ctx->mod->secs.text, 0xD65F03C0u);
}

/* Direct @objc method calling Foundation bridge helpers (String/Data/URL/Array/Dict/NSNumber/Error). */
static bool emit_bridge_export_shims(CgObjcCtx *ob, const char *mod_prefix) {
    MeBuilder *m = &ob->mod->me;
    int tx = ob->mod->secs.text;
    struct { const char *suf; ObOp op; } entries[] = {
        { "str_to_objc",       OB_STRING_TO_OBJC },
        { "str_from_objc",     OB_STRING_FROM_OBJC },
        { "data_to_objc",      OB_DATA_TO_OBJC },
        { "data_from_objc",    OB_DATA_FROM_OBJC },
        { "url_to_objc",       OB_URL_TO_OBJC },
        { "url_from_objc",     OB_URL_FROM_OBJC },
        { "int_to_nsnum",      OB_INT_TO_OBJC },
        { "nsnum_to_int",      OB_INT_FROM_OBJC },
        { "dbl_to_nsnum",      OB_DOUBLE_TO_OBJC },
        { "nsnum_to_dbl",      OB_DOUBLE_FROM_OBJC },
        { "bool_to_nsnum",     OB_BOOL_TO_OBJC },
        { "nsnum_to_bool",     OB_BOOL_FROM_OBJC },
        { "arr_int_to_objc",   OB_ARRAY_INT_TO_OBJC },
        { "arr_int_from_objc", OB_ARRAY_INT_FROM_OBJC },
        { "arr_str_to_objc",   OB_ARRAY_STRING_TO_OBJC },
        { "arr_str_from_objc", OB_ARRAY_STRING_FROM_OBJC },
        { "dict_str_to_objc",  OB_DICTIONARY_STRING_TO_OBJC },
        { "dict_str_from_objc",OB_DICTIONARY_STRING_FROM_OBJC },
        { "err_to_objc",       OB_ERROR_TO_OBJC },
        { "err_from_objc",     OB_ERROR_FROM_OBJC },
    };
    for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); i++) {
        char hsym[CG_SYM_CAP], esym[CG_SYM_CAP];
        if (!cg_objc_ensure_bridge_helper(ob, entries[i].op, hsym, sizeof(hsym))) return false;
        snprintf(esym, sizeof(esym), "_%s_%s", mod_prefix, entries[i].suf);
        cg_emit_align_text(ob->mod);
        me_def_here(m, esym, tx, true, false, false);
        me_emit_b(m, tx, hsym);
    }
    return true;
}

/* Witness thunk callback returning self.rowCount. */
static void cb_tw_row_count(CgObjcCtx *ctx, const char *type_meta_sym,
                            bool is_class, void *user_ctx) {
    (void)type_meta_sym; (void)is_class;
    const char *cls_name = (const char *)user_ctx;
    MeBuilder *m = &ctx->mod->me;
    int t = ctx->mod->secs.text;
    me_emit_u32(m, t, me_ldr_x_imm(20, 20, 0));
    emit_load_ivar_int(ctx, 20, cls_name, "rowCount", 0);
    me_emit_u32(m, t, 0xD65F03C0u);
}

static bool emit_wave28e_module(const char *mod_name, bool ios_mode, const char *out_path,
                                CgModule *out_mod, CgObjcCtx *out_ob) {
    CgModule *mod = out_mod ? out_mod : (CgModule *)calloc(1, sizeof(CgModule));
    CgObjcCtx *ob = out_ob ? out_ob : (CgObjcCtx *)calloc(1, sizeof(CgObjcCtx));
    CgObjcClassSpec *vc = (CgObjcClassSpec *)calloc(1, sizeof(CgObjcClassSpec));
    CgObjcClassSpec *hv = (CgObjcClassSpec *)calloc(1, sizeof(CgObjcClassSpec));
    CgObjcClassSpec *cell = (CgObjcClassSpec *)calloc(1, sizeof(CgObjcClassSpec));
    CgObjcClassSpec *gcell = (CgObjcClassSpec *)calloc(1, sizeof(CgObjcClassSpec));
    CgObjcClassSpec *arc = (CgObjcClassSpec *)calloc(1, sizeof(CgObjcClassSpec));
    CgObjcClassSpec *base = (CgObjcClassSpec *)calloc(1, sizeof(CgObjcClassSpec));
    bool ok = false;
    if (!mod || !ob || !vc || !hv || !cell || !gcell || !arc || !base) goto cleanup;

    cg_mod_init(mod, mod_name);
    cg_objc_init(ob, mod);

    /* 1. Exercise all Foundation bridge convenience helpers inside one stub fn. */
    cg_emit_align_text(mod);
    me_def_here(&mod->me, "l_w28e_bridge_bundle", mod->secs.text, false, false, false);
    cg_objc_emit_prologue(ob, 32);
    if (!cg_objc_emit_bridge_string_to_nsstring(ob) ||
        !cg_objc_emit_bridge_nsstring_to_string(ob) ||
        !cg_objc_emit_bridge_data_to_nsdata(ob) ||
        !cg_objc_emit_bridge_nsdata_to_data(ob) ||
        !cg_objc_emit_bridge_url_to_nsurl(ob) ||
        !cg_objc_emit_bridge_nsurl_to_url(ob) ||
        !cg_objc_emit_bridge_array_to_nsarray(ob, false) ||
        !cg_objc_emit_bridge_nsarray_to_array(ob, false) ||
        !cg_objc_emit_bridge_array_to_nsarray(ob, true) ||
        !cg_objc_emit_bridge_nsarray_to_array(ob, true) ||
        !cg_objc_emit_bridge_dict_to_nsdict(ob, false) ||
        !cg_objc_emit_bridge_nsdict_to_dict(ob, false) ||
        !cg_objc_emit_bridge_dict_to_nsdict(ob, true) ||
        !cg_objc_emit_bridge_nsdict_to_dict(ob, true) ||
        !cg_objc_emit_bridge_error_to_nserror(ob) ||
        !cg_objc_emit_bridge_nserror_to_error(ob) ||
        !cg_objc_emit_bridge_int_to_nsnumber(ob) ||
        !cg_objc_emit_bridge_nsnumber_to_int(ob, false) ||
        !cg_objc_emit_bridge_nsnumber_to_int(ob, true) ||
        !cg_objc_emit_bridge_double_to_nsnumber(ob) ||
        !cg_objc_emit_bridge_nsnumber_to_double(ob, false) ||
        !cg_objc_emit_bridge_nsnumber_to_double(ob, true) ||
        !cg_objc_emit_bridge_bool_to_nsnumber(ob) ||
        !cg_objc_emit_bridge_nsnumber_to_bool(ob, false) ||
        !cg_objc_emit_bridge_nsnumber_to_bool(ob, true) ||
        !cg_objc_emit_bridge_date_to_nsdate(ob) ||
        !cg_objc_emit_bridge_nsdate_to_date(ob) ||
        !cg_objc_emit_bridge_uuid_to_nsuuid(ob) ||
        !cg_objc_emit_bridge_nsuuid_to_uuid(ob)) {
        goto cleanup;
    }
    cg_objc_emit_epilogue(ob, 32);

    /* Export C-callable bridge wrappers for live macOS runtime test */
    if (!ios_mode && !emit_bridge_export_shims(ob, "w28e")) goto cleanup;

    /* 2. On macOS runtime mode, emit local base class `W28EBase` mimicking UIViewController/UIView. */
    if (!ios_mode) {
        base->name = "W28EMacBase";
        base->objc_name = "W28EMacBase";
        base->super_name = "NSObject";
        base->is_public = true;
        base->emit_default_init = true;
        base->emit_swift_typed_syms = true;
        base->ivars[0] = (CgObjcIvarSpec){ .name = "superMask", .kind = CGOBJC_IVAR_INT, .is_var = true, .emit_objc_property = true };
        base->ivars[1] = (CgObjcIvarSpec){ .name = "lastAnim",  .kind = CGOBJC_IVAR_INT, .is_var = true, .emit_objc_property = true };
        base->ivars[2] = (CgObjcIvarSpec){ .name = "lastRect",  .kind = CGOBJC_IVAR_CGRECT, .is_var = true, .emit_objc_property = true };
        base->nivars = 3;
        base->inst_methods[0] = (CgObjcMethodDesc){ .sel_name = "viewDidLoad", .type_enc = "v16@0:8", .is_direct_imp = true, .body_cb = cb_base_view_did_load };
        base->inst_methods[1] = (CgObjcMethodDesc){ .sel_name = "viewWillAppear:", .type_enc = "v20@0:8B16", .is_direct_imp = true, .body_cb = cb_base_view_will_appear };
        base->inst_methods[2] = (CgObjcMethodDesc){ .sel_name = "layoutSubviews", .type_enc = "v16@0:8", .is_direct_imp = true, .body_cb = cb_base_layout_subviews };
        base->inst_methods[3] = (CgObjcMethodDesc){ .sel_name = "prepareForReuse", .type_enc = "v16@0:8", .is_direct_imp = true, .body_cb = cb_base_prepare_for_reuse };
        base->inst_methods[4] = (CgObjcMethodDesc){ .sel_name = "drawRect:", .type_enc = "v48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16", .is_direct_imp = true, .body_cb = cb_base_draw_rect };
        base->inst_methods[5] = (CgObjcMethodDesc){ .sel_name = "initWithFrame:", .type_enc = "@48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16", .is_direct_imp = true, .body_cb = cb_base_init_frame };
        base->inst_methods[6] = (CgObjcMethodDesc){ .sel_name = "initWithNibName:bundle:", .type_enc = "@32@0:8@16@24", .is_direct_imp = true, .body_cb = cb_base_init_nib };
        base->inst_methods[7] = (CgObjcMethodDesc){ .sel_name = "initWithStyle:reuseIdentifier:", .type_enc = "@32@0:8q16@24", .is_direct_imp = true, .body_cb = cb_base_init_style };
        base->inst_methods[8] = (CgObjcMethodDesc){ .sel_name = "initWithCoder:", .type_enc = "@24@0:8@16", .is_direct_imp = true, .body_cb = cb_base_init_coder };
        base->ninst_methods = 9;
        if (!cg_objc_emit_class_ex(ob, base, NULL, 0, NULL, 0, NULL, 0)) goto cleanup;
    }

    /* 3. Emit Swift protocol `W28ERenderable` for ObjC subclass conformance. */
    CgProtoDesc render_pd;
    memset(&render_pd, 0, sizeof(render_pd));
    render_pd.name = "W28ERenderable";
    render_pd.is_public = true;
    render_pd.nreqs = 1;
    render_pd.reqs[0] = (CgProtoReq){ .name = "rowCount", .nparams = 0, .ret_ty = { .kind = CG_TY_INT } };
    char render_mp[CG_SYM_CAP];
    if (!cg_proto_emit_descriptor(ob, &render_pd, render_mp, sizeof(render_mp))) goto cleanup;

    /* 4. W28EViewController (UIViewController on iOS Sim, W28EMacBase on macOS). */
    vc->name = "W28EViewController";
    vc->objc_name = ios_mode ? NULL : "W28EMacVC";
    vc->super_name = ios_mode ? "UIViewController" : "W28EMacBase";
    vc->super_is_local = !ios_mode;
    vc->is_public = true;
    vc->emit_default_init = true;
    vc->use_cxx_destruct = true;
    vc->emit_objc_store_strong = true;
    vc->emit_swift_typed_syms = true;
    vc->emit_swift_vtable = true;

    vc->ivars[0] = (CgObjcIvarSpec){ .name = "rowCount",   .kind = CGOBJC_IVAR_INT, .is_var = true, .default_int = 7, .emit_objc_property = true };
    vc->ivars[1] = (CgObjcIvarSpec){ .name = "subMask",    .kind = CGOBJC_IVAR_INT, .is_var = true, .default_int = 0, .emit_objc_property = true };
    vc->ivars[2] = (CgObjcIvarSpec){ .name = "subAnim",    .kind = CGOBJC_IVAR_INT, .is_var = true, .default_int = -1, .emit_objc_property = true };
    vc->ivars[3] = (CgObjcIvarSpec){ .name = "timerTicks", .kind = CGOBJC_IVAR_INT, .is_var = true, .default_int = 0, .emit_objc_property = true };
    vc->ivars[4] = (CgObjcIvarSpec){ .name = "subRect",    .kind = CGOBJC_IVAR_CGRECT, .is_var = true, .emit_objc_property = true };
    vc->ivars[5] = (CgObjcIvarSpec){ .name = "titleText",  .kind = CGOBJC_IVAR_SWIFT_STR, .is_var = true, .default_str = "w28e-vc", .emit_objc_property = true };
    vc->nivars = 6;
    if (!cg_objc_spec_add_iboutlet_weak(vc, "headerView", ios_mode ? "UIView" : "NSObject")) goto cleanup;
    if (!cg_objc_spec_add_copy_ivar(vc, "copiedLabel", "NSString")) goto cleanup;

    vc->inits[0].kind = CGOBJC_INIT_NIB_BUNDLE;
    vc->inits[0].is_override = true;
    vc->inits[0].is_public = true;
    vc->inits[0].emit_objc_thunk = true;
    vc->inits[0].super_init_kind = CGOBJC_SUPER_INIT_NIB_BUNDLE;

    vc->inits[1].kind = CGOBJC_INIT_FRAME;
    vc->inits[1].is_override = true;
    vc->inits[1].is_public = true;
    vc->inits[1].emit_objc_thunk = true;
    vc->inits[1].super_init_kind = CGOBJC_SUPER_INIT_FRAME;

    vc->inits[2].kind = CGOBJC_INIT_STYLE_REUSE_ID;
    vc->inits[2].is_override = true;
    vc->inits[2].is_public = true;
    vc->inits[2].emit_objc_thunk = true;
    vc->inits[2].super_init_kind = CGOBJC_SUPER_INIT_STYLE_REUSE_ID;

    vc->inits[3].kind = CGOBJC_INIT_CODER;
    vc->inits[3].is_failable = true;
    vc->inits[3].is_public = true;
    vc->inits[3].emit_objc_thunk = true;
    vc->inits[3].is_fatal_error = ios_mode; /* live non-fatal on macOS, fatalError on iOS Sim */
    vc->inits[3].super_init_kind = CGOBJC_SUPER_INIT_CODER;
    vc->ninits = 4;

    cg_objc_spec_add_void_override(vc, "viewDidLoad", cb_sub_after_void, (void *)(uintptr_t)1);
    cg_objc_spec_add_bool_override(vc, "viewWillAppear:", cb_sub_after_bool, NULL);
    cg_objc_spec_add_void_override(vc, "layoutSubviews", cb_sub_after_void, (void *)(uintptr_t)4);
    cg_objc_spec_add_void_override(vc, "prepareForReuse", cb_sub_after_void, (void *)(uintptr_t)8);
    cg_objc_spec_add_cgrect_override(vc, "drawRect:", cb_sub_after_cgrect, NULL);

    cg_objc_spec_add_timer_callback(vc, "onTimerTick:", cb_timer_tick, NULL);
    vc->inst_methods[vc->ninst_methods++] = (CgObjcMethodDesc){
        .sel_name = "startTickTimer", .type_enc = "@16@0:8", .is_direct_imp = true, .body_cb = cb_start_timer
    };
    CgObjcValKind rows_p[2] = { CGOBJC_VAL_OBJC_OBJ, CGOBJC_VAL_INT };
    cg_objc_spec_add_objc_delegate_method(vc, "tableView:numberOfRowsInSection:",
                                          rows_p, 2, CGOBJC_VAL_INT, true, cb_num_rows, NULL);
    CgObjcValKind sum6_p[6] = {
        CGOBJC_VAL_INT, CGOBJC_VAL_INT, CGOBJC_VAL_INT,
        CGOBJC_VAL_INT, CGOBJC_VAL_INT, CGOBJC_VAL_INT
    };
    cg_objc_spec_add_objc_delegate_method(vc, "sumA:b:c:d:e:f:",
                                          sum6_p, 6, CGOBJC_VAL_INT, false, cb_sum6_swift, NULL);
    CgObjcValKind bool_p[1] = { CGOBJC_VAL_INT };
    cg_objc_spec_add_objc_delegate_method(vc, "isEvenDirty:",
                                          bool_p, 1, CGOBJC_VAL_BOOL, false, cb_dirty_bool_swift, NULL);

    cg_objc_spec_add_objc_protocol(vc, ios_mode ? "UITableViewDataSource" : "NSCopying");
    cg_objc_spec_add_objc_protocol(vc, ios_mode ? "UITableViewDelegate" : "NSObjectProtocol");
    if (!ios_mode) {
        cg_objc_spec_add_objc_protocol(vc, "W28EMacDataSource");
    }

    CgObjcSwiftConfSpec cf_r;
    memset(&cf_r, 0, sizeof(cf_r));
    cf_r.proto_name = "W28ERenderable";
    cf_r.proto_desc = &render_pd;
    cf_r.is_public = true;
    cf_r.emit_witness_accessor = true;
    cf_r.req_thunk_cbs[0] = cb_tw_row_count;
    cf_r.req_thunk_ctxs[0] = (void *)vc->name;
    cg_objc_spec_add_swift_conformance(vc, &cf_r);

    if (!cg_objc_emit_class_ex(ob, vc, NULL, 0, NULL, 0, NULL, 0)) goto cleanup;

    /* 5. UIView, UITableViewCell, UICollectionViewCell subclasses (iOS Sim). */
    hv->name = "W28EHeaderView";
    hv->super_name = ios_mode ? "UIView" : "NSObject";
    hv->is_public = true;
    hv->use_cxx_destruct = true;
    hv->emit_swift_typed_syms = true;
    hv->ivars[0] = (CgObjcIvarSpec){ .name = "pad", .kind = CGOBJC_IVAR_CGFLOAT, .is_var = true, .default_double = 8.0, .emit_objc_property = true };
    hv->nivars = 1;
    hv->inits[0].kind = ios_mode ? CGOBJC_INIT_FRAME : CGOBJC_INIT_CUSTOM;
    hv->inits[0].is_override = ios_mode;
    hv->inits[0].is_public = true;
    hv->inits[0].emit_objc_thunk = true;
    hv->inits[0].super_init_kind = ios_mode ? CGOBJC_SUPER_INIT_FRAME : CGOBJC_SUPER_INIT_PLAIN;
    hv->ninits = 1;
    if (ios_mode) {
        cg_objc_spec_add_void_override(hv, "layoutSubviews", NULL, NULL);
        cg_objc_spec_add_cgrect_override(hv, "drawRect:", NULL, NULL);
    }
    if (!cg_objc_emit_class_ex(ob, hv, NULL, 0, NULL, 0, NULL, 0)) goto cleanup;

    cell->name = "W28ERowCell";
    cell->super_name = ios_mode ? "UITableViewCell" : "NSObject";
    cell->is_public = true;
    cell->use_cxx_destruct = true;
    cell->emit_swift_typed_syms = true;
    cell->ivars[0] = (CgObjcIvarSpec){ .name = "reuseTag", .kind = CGOBJC_IVAR_INT, .is_var = true, .default_int = 1, .emit_objc_property = true };
    cell->nivars = 1;
    cell->inits[0].kind = ios_mode ? CGOBJC_INIT_STYLE_REUSE_ID : CGOBJC_INIT_CUSTOM;
    cell->inits[0].is_override = ios_mode;
    cell->inits[0].is_public = true;
    cell->inits[0].emit_objc_thunk = true;
    cell->inits[0].super_init_kind = ios_mode ? CGOBJC_SUPER_INIT_STYLE_REUSE_ID : CGOBJC_SUPER_INIT_PLAIN;
    cell->ninits = 1;
    if (ios_mode) cg_objc_spec_add_void_override(cell, "prepareForReuse", NULL, NULL);
    if (!cg_objc_emit_class_ex(ob, cell, NULL, 0, NULL, 0, NULL, 0)) goto cleanup;

    gcell->name = "W28EGridCell";
    gcell->super_name = ios_mode ? "UICollectionViewCell" : "NSObject";
    gcell->is_public = true;
    gcell->use_cxx_destruct = true;
    gcell->emit_swift_typed_syms = true;
    gcell->ivars[0] = (CgObjcIvarSpec){ .name = "colIdx", .kind = CGOBJC_IVAR_INT, .is_var = true, .default_int = 0, .emit_objc_property = true };
    gcell->nivars = 1;
    gcell->inits[0].kind = ios_mode ? CGOBJC_INIT_FRAME : CGOBJC_INIT_CUSTOM;
    gcell->inits[0].is_override = ios_mode;
    gcell->inits[0].is_public = true;
    gcell->inits[0].emit_objc_thunk = true;
    gcell->inits[0].super_init_kind = ios_mode ? CGOBJC_SUPER_INIT_FRAME : CGOBJC_SUPER_INIT_PLAIN;
    gcell->ninits = 1;
    if (ios_mode) cg_objc_spec_add_void_override(gcell, "prepareForReuse", NULL, NULL);
    if (!cg_objc_emit_class_ex(ob, gcell, NULL, 0, NULL, 0, NULL, 0)) goto cleanup;

    /* 6. W28EArcBox (NSObject) — exercises strong, weak, copy, weakIvarLayout & reverse .cxx_destruct! */
    arc->name = "W28EArcBox";
    arc->objc_name = ios_mode ? NULL : "W28EArcBox";
    arc->super_name = "NSObject";
    arc->is_public = true;
    arc->emit_default_init = true;
    arc->use_cxx_destruct = true;
    arc->emit_objc_store_strong = true;
    arc->emit_swift_typed_syms = true;
    arc->ivars[0] = (CgObjcIvarSpec){ .name = "probe0",   .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .is_var = true, .objc_class_name = "NSObject", .emit_objc_property = true };
    arc->ivars[1] = (CgObjcIvarSpec){ .name = "weakRef1", .kind = CGOBJC_IVAR_WEAK_OBJC_OBJ,.is_var = true, .objc_class_name = "NSObject", .emit_objc_property = true };
    arc->ivars[2] = (CgObjcIvarSpec){ .name = "probe1",   .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .is_var = true, .objc_class_name = "NSObject", .emit_objc_property = true };
    arc->ivars[3] = (CgObjcIvarSpec){ .name = "weakRef2", .kind = CGOBJC_IVAR_WEAK_OBJC_OBJ,.is_var = true, .objc_class_name = "NSObject", .emit_objc_property = true };
    arc->ivars[4] = (CgObjcIvarSpec){ .name = "copyText", .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .is_var = true, .is_copy = true, .objc_class_name = "NSString", .emit_objc_property = true };
    arc->ivars[5] = (CgObjcIvarSpec){ .name = "probe2",   .kind = CGOBJC_IVAR_OPT_OBJC_OBJ, .is_var = true, .objc_class_name = "NSObject", .emit_objc_property = true };
    arc->nivars = 6;
    if (!cg_objc_emit_class_ex(ob, arc, NULL, 0, NULL, 0, NULL, 0)) goto cleanup;

    if (out_path) {
        if (!cg_mod_write_obj(mod, out_path, ios_mode ? CG_PLAT_IOS_SIM : CG_PLAT_MACOS)) goto cleanup;
    }
    ok = true;

cleanup:
    free(base); free(arc); free(gcell); free(cell); free(hv); free(vc);
    if (!out_mod) { cg_mod_free(mod); free(mod); }
    if (!out_ob)  { free(ob); }
    return ok;
}

static int run_unit_tests(void) {
    CgModule *mod = (CgModule *)calloc(1, sizeof(CgModule));
    CgObjcCtx *ob = (CgObjcCtx *)calloc(1, sizeof(CgObjcCtx));
    check(mod && ob, "alloc test module/ctx");
    check(emit_wave28e_module("W28EMod", true, NULL, mod, ob), "emit W28EMod succeeds");

    /* 1. Verify UIKit classes, init(nibName:bundle:), init(frame:), init(style:reuseIdentifier:), init?(coder:) */
    const char *nib_cfc = "_$s7W28EMod0A15EViewControllerC7nibName6bundleACSSSg_So8NSBundleCSgtcfc";
    const char *nib_to  = "_$s7W28EMod0A15EViewControllerC7nibName6bundleACSSSg_So8NSBundleCSgtcfcTo";
    check(find_sym(&mod->me, nib_cfc) >= 0, "VC init(nibName:bundle:) cfc emitted");
    check(find_sym(&mod->me, nib_to) >= 0, "VC init(nibName:bundle:) cfcTo emitted");
    check(func_calls_sym(&mod->me, nib_cfc, "_objc_msgSendSuper2"), "VC nib cfc calls objc_msgSendSuper2");
    check(func_calls_sym(&mod->me, nib_cfc, "___rapid_ob_W28EMod_string_to_objc"), "VC nib cfc bridges nibName");
    check(func_calls_sym(&mod->me, nib_to, "___rapid_ob_W28EMod_string_from_objc"), "VC nib cfcTo bridges NSString");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "initWithNibName:bundle:"), "sel initWithNibName:bundle:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "initWithFrame:"), "sel initWithFrame:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "initWithStyle:reuseIdentifier:"), "sel initWithStyle:reuseIdentifier:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "initWithCoder:"), "sel initWithCoder:");

    /* 2. Verify lifecycle overrides (void, BOOL, CGRect HFA) */
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "viewDidLoad"), "sel viewDidLoad");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "viewWillAppear:"), "sel viewWillAppear:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "layoutSubviews"), "sel layoutSubviews");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "prepareForReuse"), "sel prepareForReuse");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "drawRect:"), "sel drawRect:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__cstring", "v20@0:8B16"), "BOOL override enc");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__cstring", "v48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16"), "CGRect override enc");

    /* 3. Verify NSTimer callback, UITableViewDataSource/Delegate, 6-arg selector, copy property attr */
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "onTimerTick:"), "sel onTimerTick:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "scheduledTimerWithTimeInterval:target:selector:userInfo:repeats:"), "sel scheduledTimerWithTimeInterval...");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "tableView:numberOfRowsInSection:"), "sel tableView:numberOfRowsInSection:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__objc_methname", "sumA:b:c:d:e:f:"), "sel sumA:b:c:d:e:f:");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__cstring", "T@\"NSString\",C,N,VcopiedLabel"), "copy property attr on copiedLabel");
    check(sec_contains_cstr(&mod->me, "__TEXT", "__cstring", "T@\"NSString\",C,N,VcopyText"), "copy property attr on copyText");
    check(find_sym(&mod->me, "__OBJC_PROTOCOL_$_UITableViewDataSource") >= 0, "UITableViewDataSource protocol emitted");
    check(find_sym(&mod->me, "__OBJC_PROTOCOL_$_UITableViewDelegate") >= 0, "UITableViewDelegate protocol emitted");

    /* 4. Verify copy setter invokes copy selector & objc_storeStrong */
    check(func_calls_sym(&mod->me, "_$s7W28EMod0A7EArcBoxC8copyTextObjcS", "_objc_msgSend"), "copy setter invokes msgSend(copy)");
    check(func_calls_sym(&mod->me, "_$s7W28EMod0A7EArcBoxC8copyTextObjcS", "_objc_storeStrong"), "copy setter uses objc_storeStrong");

    /* 5. Verify .cxx_destruct reverse release order on W28EArcBox:
     *    probe2 (ivar[5]) -> copyText (ivar[4]) -> weakRef2 (ivar[3]) -> probe1 (ivar[2]) -> weakRef1 (ivar[1]) -> probe0 (ivar[0]) */
    const char *dtor = "_$s7W28EMod0A7EArcBoxCfETo";
    check(find_sym(&mod->me, dtor) >= 0, "W28EArcBox .cxx_destruct emitted");
    check(func_calls_sym(&mod->me, dtor, "_objc_storeStrong"), ".cxx_destruct uses objc_storeStrong(nil)");
    check(func_calls_sym(&mod->me, dtor, "_objc_destroyWeak"), ".cxx_destruct uses objc_destroyWeak");
    uint32_t off_p2 = func_first_reloc_off(&mod->me, dtor, "_$s7W28EMod0A7EArcBoxC6probe2So8NSObjectCSgvpWvd");
    uint32_t off_cp = func_first_reloc_off(&mod->me, dtor, "_$s7W28EMod0A7EArcBoxC8copyTextSo8NSStringCSgvpWvd");
    uint32_t off_w2 = func_first_reloc_off(&mod->me, dtor, "_$s7W28EMod0A7EArcBoxC8weakRef2So8NSObjectCSgvpWvd");
    uint32_t off_p1 = func_first_reloc_off(&mod->me, dtor, "_$s7W28EMod0A7EArcBoxC6probe1So8NSObjectCSgvpWvd");
    uint32_t off_w1 = func_first_reloc_off(&mod->me, dtor, "_$s7W28EMod0A7EArcBoxC8weakRef1So8NSObjectCSgvpWvd");
    uint32_t off_p0 = func_first_reloc_off(&mod->me, dtor, "_$s7W28EMod0A7EArcBoxC6probe0So8NSObjectCSgvpWvd");
    check(off_p2 != (uint32_t)-1 && off_p2 < off_cp && off_cp < off_w2 &&
          off_w2 < off_p1 && off_p1 < off_w1 && off_w1 < off_p0,
          ".cxx_destruct destroys ivars in strict reverse order");

    /* 6. Verify weakIvarLayout is populated on W28EArcBox class_ro_t (+56) with exact bytes {0x11, 0x11, 0x00} */
    const char *ro_sym = "__DATA__TtC7W28EMod10W28EArcBox";
    check(sym_reloc_at_points_to_prefix(&mod->me, ro_sym, 56, "l_ob.wlay."), "class_ro_t weakIvarLayout points to l_ob.wlay.*");
    const uint8_t want_wlay[3] = { 0x11u, 0x11u, 0x00u };
    int found_wlay = 0;
    for (int i = 0; i < mod->me.nsecs; i++) {
        const MeSec *s = &mod->me.secs[i];
        if (strcmp(s->sectname, "__cstring") != 0 || s->len < 3) continue;
        for (size_t o = 0; o + 3 <= s->len; o++) {
            if (memcmp(s->data + o, want_wlay, 3) == 0) { found_wlay = 1; break; }
        }
    }
    check(found_wlay, "weakIvarLayout contains exact bytes {0x11, 0x11, 0x00}");
    check(read_sym_u64(&mod->me, ro_sym, 0) == 0x0000000800000184ULL, "class_ro_t flags=0x184 instanceStart=8");

    /* 7. Verify ALL typed convenience bridges emitted & deduped */
    const char *want_bridges[] = {
        "___rapid_ob_W28EMod_string_to_objc",
        "___rapid_ob_W28EMod_string_from_objc",
        "___rapid_ob_W28EMod_data_to_objc",
        "___rapid_ob_W28EMod_data_from_objc",
        "___rapid_ob_W28EMod_url_to_objc",
        "___rapid_ob_W28EMod_url_from_objc",
        "___rapid_ob_W28EMod_array_int_to_objc",
        "___rapid_ob_W28EMod_array_string_to_objc",
        "___rapid_ob_W28EMod_dictionary_int_to_objc",
        "___rapid_ob_W28EMod_dictionary_string_to_objc",
        "___rapid_ob_W28EMod_error_to_objc",
        "___rapid_ob_W28EMod_error_from_objc",
        "___rapid_ob_W28EMod_int_to_objc",
        "___rapid_ob_W28EMod_int_from_objc",
        "___rapid_ob_W28EMod_int_conditional",
        "___rapid_ob_W28EMod_double_to_objc",
        "___rapid_ob_W28EMod_double_from_objc",
        "___rapid_ob_W28EMod_double_conditional",
        "___rapid_ob_W28EMod_bool_to_objc",
        "___rapid_ob_W28EMod_bool_from_objc",
        "___rapid_ob_W28EMod_bool_conditional",
        "___rapid_ob_W28EMod_date_to_objc",
        "___rapid_ob_W28EMod_date_from_objc",
        "___rapid_ob_W28EMod_uuid_to_objc",
        "___rapid_ob_W28EMod_uuid_from_objc",
        NULL
    };
    for (int i = 0; want_bridges[i]; i++) {
        check(sym_is_private_ext(&mod->me, want_bridges[i]), want_bridges[i]);
    }
    size_t nsyms_before = mod->me.nsyms;
    check(cg_objc_emit_bridge_int_to_nsnumber(ob), "dedup int_to_nsnumber");
    check(cg_objc_emit_bridge_date_to_nsdate(ob), "dedup date_to_nsdate");
    check(cg_objc_emit_bridge_uuid_to_nsuuid(ob), "dedup uuid_to_nsuuid");
    check(mod->me.nsyms == nsyms_before, "dedup added 0 extra symbols");

    /* 8. Bounds / NULL rejection */
    check(!cg_objc_spec_add_copy_ivar(NULL, "x", "NSString"), "NULL spec copy ivar rejected");
    check(!cg_objc_spec_add_void_override(NULL, "viewDidLoad", NULL, NULL), "NULL spec void override rejected");
    check(!cg_objc_spec_add_bool_override(NULL, "viewWillAppear:", NULL, NULL), "NULL spec bool override rejected");
    check(!cg_objc_spec_add_cgrect_override(NULL, "drawRect:", NULL, NULL), "NULL spec cgrect override rejected");
    check(!cg_objc_spec_add_timer_callback(NULL, "tick:", NULL, NULL), "NULL spec timer callback rejected");

    check(cg_mod_write_obj(mod, "/tmp/w28e_unit_ios.o", CG_PLAT_IOS_SIM), "write /tmp/w28e_unit_ios.o");
    cg_mod_free(mod);
    free(mod);
    free(ob);
    printf("WAVE28E_UNIT_SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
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
        if (!emit_wave28e_module("W28EMod", true, out_path, NULL, NULL)) {
            fprintf(stderr, "ios-sim emit failed\n");
            return 1;
        }
        printf("EMIT_IOS_SIM_OK: %s\n", out_path);
        return 0;
    }
    if (strcmp(mode, "macos-rt") == 0 && out_path) {
        if (!emit_wave28e_module("W28EMacMod", false, out_path, NULL, NULL)) {
            fprintf(stderr, "macos-rt emit failed\n");
            return 1;
        }
        printf("EMIT_MACOS_RT_OK: %s\n", out_path);
        return 0;
    }
    fprintf(stderr, "usage: %s --mode [unit|ios-sim|macos-rt] [--out path]\n", argv[0]);
    return 2;
}
