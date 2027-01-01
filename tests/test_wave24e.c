/*
 * test_wave24e.c — End-to-end verification for Wave-24E (codegen_type.{h,c}):
 *   1. Multi-level class inheritance (Base -> Mid -> Leaf) with exact Swift 6.4.4
 *      class metadata offsets, Mm/Mf/N/Mn/MF/OverrideTable, `super.method()` dispatch,
 *      `required init` metatype dispatch, `convenience init` dynamic delegation,
 *      and `is` / `as?` / `as!` dynamic casts.
 *   2. Full `deinit` ARC teardown releasing strong, weak (`swift_weakDestroy`),
 *      unowned (`swift_unownedRelease`), String, Array, Dictionary, optional Closure,
 *      and lazy String/Class ivars in EXACT reverse order (verified via RevParent -> 321).
 *   3. `lazy var` storage (`T?` backing slot + on-demand initializer helper + cache +
 *      setter + modify coroutine `vM`) for Int, Double, Bool, String, Class.
 *   4. Live `swiftc 6.4.4` `-Onone` and `-O` differential runs + 1000x alloc/dealloc
 *      ARC stress loop + `leaks -atExit` (0 leaks, 0 bytes).
 */
#include "../src/codegen_type.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_pass = 0;
static int g_fail = 0;

static void check_true(const char *name, bool cond, const char *detail) {
    if (cond) {
        printf("[PASS] %s\n", name);
        g_pass++;
    } else {
        printf("[FAIL] %s: %s\n", name, detail ? detail : "assertion failed");
        g_fail++;
    }
}

static int run_cmd_capture(const char *cmd, char *out, size_t cap) {
    FILE *fp = popen(cmd, "r");
    if (!fp) return -1;
    size_t n = 0;
    while (n + 1 < cap) {
        size_t r = fread(out + n, 1, cap - 1 - n, fp);
        if (r == 0) break;
        n += r;
    }
    out[n] = '\0';
    int st = pclose(fp);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void write_text(const char *path, const char *txt) {
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    fwrite(txt, 1, strlen(txt), f);
    fclose(f);
}

/* ---- Local arm64 helpers for custom callbacks in test_wave24e ---- */
static inline uint32_t t_ret(void) { return 0xD65F03C0u; }
static inline uint32_t t_blr(int rn) { return 0xD63F0000u | ((uint32_t)rn << 5); }
static inline uint32_t t_stp_pre(int r1, int r2, int imm) {
    return 0xA9800000u | (((uint32_t)(imm / 8) & 0x7Fu) << 15) | ((uint32_t)r2 << 10) | (31u << 5) | (uint32_t)r1;
}
static inline uint32_t t_ldp_post(int r1, int r2, int imm) {
    return 0xA8C00000u | (((uint32_t)(imm / 8) & 0x7Fu) << 15) | ((uint32_t)r2 << 10) | (31u << 5) | (uint32_t)r1;
}
static inline uint32_t t_mul_x(int rd, int rn, int rm) {
    return 0x9B007C00u | ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | (uint32_t)rd;
}

static void emit_inc_global(CgModule *mod, const char *global_name, int64_t delta) {
    MeBuilder *m = &mod->me;
    int tx = mod->secs.text;
    char vau[CG_SYM_CAP];
    snprintf(vau, sizeof(vau), "_$s%zu%s%zu%sSivau",
             strlen(mod->module_name), mod->module_name, strlen(global_name), global_name);
    me_emit_u32(m, tx, me_sub_imm(31, 31, 64));
    me_emit_u32(m, tx, t_stp_pre(29, 30, -16));
    me_emit_u32(m, tx, me_add_imm(29, 31, 0));
    me_emit_bl(m, tx, vau);
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 16));
    me_emit_u32(m, tx, me_add_imm(1, 31, 24));
    me_emit_u32(m, tx, me_movz_w(2, 0x21));
    me_emit_u32(m, tx, me_movz_x(3, 0));
    me_emit_bl(m, tx, "_swift_beginAccess");
    me_emit_u32(m, tx, me_ldr_x_imm(9, 31, 16));
    me_emit_u32(m, tx, me_ldr_x_imm(8, 9, 0));
    me_emit_mov_imm64(m, tx, 10, (uint64_t)delta);
    cg_emit_checked_add(m, tx, 8, 8, 10);
    me_emit_u32(m, tx, me_str_x_imm(8, 9, 0));
    me_emit_u32(m, tx, me_add_imm(0, 31, 24));
    me_emit_bl(m, tx, "_swift_endAccess");
    me_emit_u32(m, tx, t_ldp_post(29, 30, 16));
    me_emit_u32(m, tx, me_add_imm(31, 31, 64));
}

/* RevChild.deinit: gRevOrder = gRevOrder * 10 + self.id */
static void emit_rev_child_deinit(CgModule *mod, const void *owner_desc, void *user_ctx) {
    (void)owner_desc;
    (void)user_ctx;
    MeBuilder *m = &mod->me;
    int tx = mod->secs.text;
    char vau[CG_SYM_CAP];
    snprintf(vau, sizeof(vau), "_$s%zu%s9gRevOrderSivau",
             strlen(mod->module_name), mod->module_name);
    me_emit_u32(m, tx, me_sub_imm(31, 31, 64));
    me_emit_u32(m, tx, t_stp_pre(29, 30, -16));
    me_emit_u32(m, tx, me_add_imm(29, 31, 0));
    me_emit_u32(m, tx, me_str_x_imm(20, 31, 48));
    me_emit_bl(m, tx, vau);
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 16));
    me_emit_u32(m, tx, me_add_imm(1, 31, 24));
    me_emit_u32(m, tx, me_movz_w(2, 0x21));
    me_emit_u32(m, tx, me_movz_x(3, 0));
    me_emit_bl(m, tx, "_swift_beginAccess");
    me_emit_u32(m, tx, me_ldr_x_imm(9, 31, 16));
    me_emit_u32(m, tx, me_ldr_x_imm(8, 9, 0));
    me_emit_mov_imm64(m, tx, 10, 10);
    me_emit_u32(m, tx, t_mul_x(8, 8, 10));
    me_emit_u32(m, tx, me_ldr_x_imm(20, 31, 48));
    me_emit_u32(m, tx, me_ldr_x_imm(11, 20, 16)); /* self.id at offset 16 */
    cg_emit_checked_add(m, tx, 8, 8, 11);
    me_emit_u32(m, tx, me_str_x_imm(8, 9, 0));
    me_emit_u32(m, tx, me_add_imm(0, 31, 24));
    me_emit_bl(m, tx, "_swift_endAccess");
    me_emit_u32(m, tx, t_ldp_post(29, 30, 16));
    me_emit_u32(m, tx, me_add_imm(31, 31, 64));
}

/* Base.lazy computed: Int -> gLazyEvals += 1; return self.a * 10 */
static void emit_lazy_computed(CgModule *mod, const void *owner_desc, void *user_ctx) {
    (void)owner_desc;
    (void)user_ctx;
    MeBuilder *m = &mod->me;
    int tx = mod->secs.text;
    me_emit_u32(m, tx, me_sub_imm(31, 31, 32));
    me_emit_u32(m, tx, me_str_x_imm(20, 31, 0));
    me_emit_u32(m, tx, t_stp_pre(29, 30, -16));
    me_emit_u32(m, tx, me_add_imm(29, 31, 0));
    emit_inc_global(mod, "gLazyEvals", 1);
    me_emit_u32(m, tx, t_ldp_post(29, 30, 16));
    me_emit_u32(m, tx, me_ldr_x_imm(20, 31, 0));
    me_emit_u32(m, tx, me_ldr_x_imm(8, 20, 16)); /* self.a */
    me_emit_mov_imm64(m, tx, 9, 10);
    cg_emit_checked_mul(m, tx, 0, 8, 9);
    me_emit_u32(m, tx, me_add_imm(31, 31, 32));
    me_emit_u32(m, tx, t_ret());
}

/* Base.lazyLabel: String -> gLazyEvals += 1; return heap-allocated 35-byte string */
static void emit_lazy_label(CgModule *mod, const void *owner_desc, void *user_ctx) {
    (void)owner_desc;
    (void)user_ctx;
    MeBuilder *m = &mod->me;
    int tx = mod->secs.text;
    const char *lit = "lazy-string-heap-allocated-01234567";
    me_emit_u32(m, tx, t_stp_pre(29, 30, -16));
    me_emit_u32(m, tx, me_add_imm(29, 31, 0));
    emit_inc_global(mod, "gLazyEvals", 1);
    cg_emit_load_string_lit(mod, lit, strlen(lit));
    me_emit_u32(m, tx, t_ldp_post(29, 30, 16));
    me_emit_u32(m, tx, t_ret());
}

/* Base.lazyTag: Tag -> gLazyEvals += 1; return Tag(id: self.a + 100) */
static void emit_lazy_tag(CgModule *mod, const void *owner_desc, void *user_ctx) {
    (void)owner_desc;
    (void)user_ctx;
    MeBuilder *m = &mod->me;
    int tx = mod->secs.text;
    me_emit_u32(m, tx, me_sub_imm(31, 31, 32));
    me_emit_u32(m, tx, me_str_x_imm(20, 31, 0));
    me_emit_u32(m, tx, t_stp_pre(29, 30, -16));
    me_emit_u32(m, tx, me_add_imm(29, 31, 0));
    emit_inc_global(mod, "gLazyEvals", 1);
    me_emit_u32(m, tx, me_movz_x(0, 0));
    me_emit_bl(m, tx, "_$s7Wave24E3TagCMa");
    me_emit_u32(m, tx, me_mov_x(20, 0));
    me_emit_u32(m, tx, me_ldr_x_imm(8, 31, 16)); /* saved self (shifted by stp_pre -16!) */
    me_emit_u32(m, tx, me_ldr_x_imm(0, 8, 16));  /* self.a */
    me_emit_mov_imm64(m, tx, 9, 100);
    cg_emit_checked_add(m, tx, 0, 0, 9);
    me_emit_bl(m, tx, "_$s7Wave24E3TagC2idACSi_tcfC");
    me_emit_u32(m, tx, t_ldp_post(29, 30, 16));
    me_emit_u32(m, tx, me_add_imm(31, 31, 32));
    me_emit_u32(m, tx, t_ret());
}

/* Base.lazyDouble: Double -> return 3.25 */
static void emit_lazy_double(CgModule *mod, const void *owner_desc, void *user_ctx) {
    (void)owner_desc;
    (void)user_ctx;
    double v = 3.25;
    uint64_t bits = 0;
    memcpy(&bits, &v, 8);
    me_emit_fmov_d_imm64(&mod->me, mod->secs.text, 0, bits);
    me_emit_u32(&mod->me, mod->secs.text, t_ret());
}

/* Base.lazyBool: Bool -> return true */
static void emit_lazy_bool(CgModule *mod, const void *owner_desc, void *user_ctx) {
    (void)owner_desc;
    (void)user_ctx;
    me_emit_u32(&mod->me, mod->secs.text, me_movz_w(0, 1));
    me_emit_u32(&mod->me, mod->secs.text, t_ret());
}

typedef struct {
    CgtRegistry *reg;
    int super_idx;
    const char *own_field_name;
    uint32_t base_vtable_init_off;
} OverrideCtx;

/* Override value(): return super.value() + self.<own_field_name> */
static void emit_override_value(CgModule *mod, const void *owner_desc, void *user_ctx) {
    const CgtClassDesc *c = (const CgtClassDesc *)owner_desc;
    OverrideCtx *ctx = (OverrideCtx *)user_ctx;
    MeBuilder *m = &mod->me;
    int tx = mod->secs.text;
    uint32_t foff = 0;
    for (int i = 0; i < c->nfields; i++) {
        if (strcmp(c->fields[i].name, ctx->own_field_name) == 0) {
            foff = c->fields[i].offset;
            break;
        }
    }
    me_emit_u32(m, tx, me_sub_imm(31, 31, 32));
    me_emit_u32(m, tx, me_str_x_imm(20, 31, 0));
    me_emit_u32(m, tx, t_stp_pre(29, 30, -16));
    me_emit_u32(m, tx, me_add_imm(29, 31, 0));
    /* Static super.value() dispatch */
    cgt_emit_super_method_call(ctx->reg, ctx->super_idx, "value", NULL, 0, cgt_ty_int());
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 24)); /* sp+8 before stp_pre -> sp+24 after */
    me_emit_u32(m, tx, me_ldr_x_imm(20, 31, 16));
    me_emit_u32(m, tx, me_ldr_x_imm(8, 20, foff));
    me_emit_u32(m, tx, me_ldr_x_imm(9, 31, 24));
    cg_emit_checked_add(m, tx, 0, 9, 8);
    me_emit_u32(m, tx, t_ldp_post(29, 30, 16));
    me_emit_u32(m, tx, me_add_imm(31, 31, 32));
    me_emit_u32(m, tx, t_ret());
}

/* Base.convenience init(simple: Int, uref: Tag) -> dynamic vtable dispatch to self.init(a: simple, name: "conv", uref: uref) */
static void emit_base_conv_init(CgModule *mod, const void *owner_desc, void *user_ctx) {
    OverrideCtx *ctx = (OverrideCtx *)user_ctx;
    (void)owner_desc;
    MeBuilder *m = &mod->me;
    int tx = mod->secs.text;
    me_emit_u32(m, tx, me_sub_imm(31, 31, 64));
    me_emit_u32(m, tx, t_stp_pre(29, 30, -16));
    me_emit_u32(m, tx, me_add_imm(29, 31, 0));
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 16));  /* simple */
    me_emit_u32(m, tx, me_str_x_imm(1, 31, 24));  /* uref (guaranteed) */
    me_emit_u32(m, tx, me_str_x_imm(20, 31, 48)); /* dynamic metatype self */
    cg_emit_load_string_lit(mod, "conv", 4);
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 32));
    me_emit_u32(m, tx, me_str_x_imm(1, 31, 40));
    /* Forward incoming +1 owned uref directly to designated init (no extra retain) */
    me_emit_u32(m, tx, me_ldr_x_imm(0, 31, 16));  /* a = simple */
    me_emit_u32(m, tx, me_ldr_x_imm(1, 31, 32));  /* name.0 */
    me_emit_u32(m, tx, me_ldr_x_imm(2, 31, 40));  /* name.1 */
    me_emit_u32(m, tx, me_ldr_x_imm(3, 31, 24));  /* uref (+1) */
    me_emit_u32(m, tx, me_ldr_x_imm(20, 31, 48)); /* metatype */
    /* Dynamic vtable dispatch through [x20 + base_vtable_init_off] */
    me_emit_u32(m, tx, me_ldr_x_imm(8, 20, ctx->base_vtable_init_off));
    me_emit_u32(m, tx, t_blr(8));
    me_emit_u32(m, tx, t_ldp_post(29, 30, 16));
    me_emit_u32(m, tx, me_add_imm(31, 31, 64));
    me_emit_u32(m, tx, t_ret());
}

static void test_mangling_and_layout(void) {
    char buf[CG_SYM_CAP];
    CgtRegistry *reg = calloc(1, sizeof(*reg));
    CgModule *mod = calloc(1, sizeof(*mod));
    assert(reg && mod);
    cg_mod_init(mod, "Wave24E");
    cgt_init(reg, mod);

    CgtClassDesc tag = {0};
    tag.name = "Tag";
    tag.is_public = true;
    tag.nfields = 1;
    tag.fields[0] = (CgtField){ "id", cgt_ty_int(), 0, false, false, false, 0 };
    int tag_idx = cgt_add_class(reg, &tag);

    cgt_mangle_member_sym(buf, sizeof(buf), "Wave24E", "Base", 'C', "items", NULL, 0, cgt_ty_array(), "vg");
    check_true("mangle_array_vg", strcmp(buf, "_$s7Wave24E4BaseC5itemsSaySiGvg") == 0, buf);

    cgt_mangle_member_sym(buf, sizeof(buf), "Wave24E", "Base", 'C', "map", NULL, 0, cgt_ty_dict(), "vg");
    check_true("mangle_dict_vg", strcmp(buf, "_$s7Wave24E4BaseC3mapSDySSSiGvg") == 0, buf);

    cgt_mangle_member_sym(buf, sizeof(buf), "Wave24E", "Base", 'C', "cb", NULL, 0, cgt_ty_opt_closure(), "vg");
    check_true("mangle_opt_closure_vg", strcmp(buf, "_$s7Wave24E4BaseC2cbSiycSgvg") == 0, buf);

    cgt_mangle_member_sym(buf, sizeof(buf), "Wave24E", "Base", 'C', "ld", NULL, 0, cgt_ty_opt_double(), "vg");
    check_true("mangle_opt_double_vg", strcmp(buf, "_$s7Wave24E4BaseC2ldSdSgvg") == 0, buf);

    cgt_mangle_member_sym(buf, sizeof(buf), "Wave24E", "Base", 'C', "lb", NULL, 0, cgt_ty_opt_bool(), "vg");
    check_true("mangle_opt_bool_vg", strcmp(buf, "_$s7Wave24E4BaseC2lbSbSgvg") == 0, buf);

    CgtParam leaf_p[6] = {
        { "a", "a", cgt_ty_int() },
        { "b", "b", cgt_ty_int() },
        { "c", "c", cgt_ty_int() },
        { "name", "name", cgt_ty_string() },
        { "extra", "extra", cgt_ty_string() },
        { "uref", "uref", cgt_ty_class(reg, tag_idx) },
    };
    cgt_mangle_member_sym(buf, sizeof(buf), "Wave24E", "Leaf", 'C', "", leaf_p, 6, cgt_ty_void(), "cfC");
    check_true("mangle_leaf_init_rle",
               strcmp(buf, "_$s7Wave24E4LeafC1a1b1c4name5extra4urefACSi_S2iS2SAA3TagCtcfC") == 0, buf);

    cg_mod_free(mod);
    free(mod);
    free(reg);
}

static bool emit_wave24e_module(const char *obj_path) {
    CgModule *mod = calloc(1, sizeof(*mod));
    CgtRegistry *reg = calloc(1, sizeof(*reg));
    assert(mod && reg);
    cg_mod_init(mod, "Wave24E");
    cgt_init(reg, mod);

    cgt_emit_global_int(reg, "gDeinitLog", true);
    cgt_emit_global_int(reg, "gTagDeinits", true);
    cgt_emit_global_int(reg, "gLazyEvals", true);
    cgt_emit_global_int(reg, "gRevOrder", true);

    /* class Tag { let id: Int; init(id:); deinit { gTagDeinits += 1 } } */
    CgtClassDesc tag = {0};
    tag.name = "Tag";
    tag.is_public = true;
    tag.nfields = 1;
    tag.fields[0] = (CgtField){ "id", cgt_ty_int(), 0, false, false, false, 0 };
    tag.ninit_params = 1;
    tag.init_field_indices[0] = 0;
    tag.deinit_inc_global = "gTagDeinits";
    int tag_idx = cgt_add_class(reg, &tag);

    /* class RevChild { let id: Int; init(id:); deinit { gRevOrder = gRevOrder * 10 + id } } */
    CgtClassDesc rev_child = {0};
    rev_child.name = "RevChild";
    rev_child.is_public = true;
    rev_child.nfields = 1;
    rev_child.fields[0] = (CgtField){ "id", cgt_ty_int(), 0, false, false, false, 0 };
    rev_child.ninit_params = 1;
    rev_child.init_field_indices[0] = 0;
    rev_child.deinit_custom_cb = emit_rev_child_deinit;
    int rev_child_idx = cgt_add_class(reg, &rev_child);

    /* class RevParent { let first: RevChild; let second: RevChild; let third: RevChild } */
    CgtClassDesc rev_parent = {0};
    rev_parent.name = "RevParent";
    rev_parent.is_public = true;
    rev_parent.nfields = 3;
    rev_parent.fields[0] = (CgtField){ "first",  cgt_ty_class(reg, rev_child_idx), 0, false, false, false, 0 };
    rev_parent.fields[1] = (CgtField){ "second", cgt_ty_class(reg, rev_child_idx), 0, false, false, false, 1 };
    rev_parent.fields[2] = (CgtField){ "third",  cgt_ty_class(reg, rev_child_idx), 0, false, false, false, 2 };
    rev_parent.ninit_params = 3;
    rev_parent.init_field_indices[0] = 0;
    rev_parent.init_field_indices[1] = 1;
    rev_parent.init_field_indices[2] = 2;
    int rev_parent_idx = cgt_add_class(reg, &rev_parent);

    /* class Base */
    CgtClassDesc base = {0};
    base.name = "Base";
    base.is_public = true;
    base.nfields = 13;
    base.fields[0]  = (CgtField){ "a",         cgt_ty_int(),                0, false, false, false, 0 };
    base.fields[1]  = (CgtField){ "name",      cgt_ty_string(),             0, true,  false, false, 1 };
    base.fields[2]  = (CgtField){ "items",     cgt_ty_array(),              0, true,  false, false, 2 };
    base.fields[3]  = (CgtField){ "map",       cgt_ty_dict(),               0, true,  false, false, 3 };
    base.fields[4]  = (CgtField){ "cb",        cgt_ty_opt_closure(),        0, true,  true,  false, 4 };
    base.fields[5]  = (CgtField){ "wref",      cgt_ty_weak_class(reg, tag_idx),    0, true, true,  false, 5 };
    base.fields[6]  = (CgtField){ "uref",      cgt_ty_unowned_class(reg, tag_idx), 0, true, false, false, 6 };
    base.fields[7]  = (CgtField){ "strongRef", cgt_ty_opt_class(reg, tag_idx),     0, true, true,  false, 7 };
    base.fields[8]  = (CgtField){ "computed",   cgt_ty_int(),    0, true, false, false, 8,  true, emit_lazy_computed, NULL, 0, {0} };
    base.fields[9]  = (CgtField){ "lazyLabel",  cgt_ty_string(), 0, true, false, false, 9,  true, emit_lazy_label,    NULL, 0, {0} };
    base.fields[10] = (CgtField){ "lazyTag",    cgt_ty_class(reg, tag_idx), 0, true, false, false, 10, true, emit_lazy_tag, NULL, 0, {0} };
    base.fields[11] = (CgtField){ "lazyDouble", cgt_ty_double(), 0, true, false, false, 11, true, emit_lazy_double,   NULL, 0, {0} };
    base.fields[12] = (CgtField){ "lazyBool",   cgt_ty_bool(),   0, true, false, false, 12, true, emit_lazy_bool,     NULL, 0, {0} };

    base.ninit_params = 3;
    base.init_field_indices[0] = 0; /* a */
    base.init_field_indices[1] = 1; /* name */
    base.init_field_indices[2] = 6; /* uref */
    base.is_required_init = true;
    base.deinit_inc_global = "gDeinitLog";
    base.primary_deinit_inc_delta = 10;

    /* Count Base var fields to compute exact vtable slot byte offset for Base.init(a:name:uref:) */
    uint32_t base_vars = 0;
    for (int i = 0; i < base.nfields; i++) if (base.fields[i].is_var) base_vars++;
    static OverrideCtx base_conv_ctx;
    base_conv_ctx.reg = reg;
    base_conv_ctx.super_idx = -1;
    base_conv_ctx.base_vtable_init_off = (10u + (uint32_t)base.nfields + base_vars * 3u) * 8u;

    /* Base.convenience init(simple: Int, uref: Tag) */
    base.nextra_inits = 1;
    base.extra_inits[0].nparams = 2;
    base.extra_inits[0].params[0] = (CgtParam){ "simple", "simple", cgt_ty_int() };
    base.extra_inits[0].params[1] = (CgtParam){ "uref",   "uref",   cgt_ty_class(reg, tag_idx) };
    base.extra_inits[0].is_convenience = true;
    base.extra_inits[0].is_public = true;
    base.extra_inits[0].delegate_init_idx = -1;
    base.extra_inits[0].custom_cfc_cb = emit_base_conv_init;
    base.extra_inits[0].custom_ctx = &base_conv_ctx;

    base.nmethods = 1;
    base.methods[0] = (CgtMethodDesc){
        .name = "value",
        .ret_ty = cgt_ty_int(),
        .is_public = true,
        .body_kind = CGT_BODY_RETURN_SELF_FIELD,
        .field_name = "a",
    };
    int base_idx = cgt_add_class(reg, &base);

    /* class Mid: Base */
    static OverrideCtx mid_val_ctx;
    mid_val_ctx.reg = reg;
    mid_val_ctx.super_idx = base_idx;
    mid_val_ctx.own_field_name = "b";

    CgtClassDesc mid = {0};
    mid.name = "Mid";
    mid.is_public = true;
    mid.has_super = true;
    mid.super_class_idx = base_idx;
    mid.nfields = 1;
    mid.fields[0] = (CgtField){ "b", cgt_ty_int(), 0, true, false, false, 0 };
    mid.deinit_inc_global = "gDeinitLog";
    mid.primary_deinit_inc_delta = 100;

    mid.nextra_inits = 2;
    /* Mid.init(a: Int, b: Int, name: String, uref: Tag) */
    mid.extra_inits[0].nparams = 4;
    mid.extra_inits[0].params[0] = (CgtParam){ "a",    "a",    cgt_ty_int() };
    mid.extra_inits[0].params[1] = (CgtParam){ "b",    "b",    cgt_ty_int() };
    mid.extra_inits[0].params[2] = (CgtParam){ "name", "name", cgt_ty_string() };
    mid.extra_inits[0].params[3] = (CgtParam){ "uref", "uref", cgt_ty_class(reg, tag_idx) };
    mid.extra_inits[0].is_public = true;
    mid.extra_inits[0].chains_to_super = true;
    mid.extra_inits[0].super_init_nparams = 3;
    mid.extra_inits[0].super_init_param_map[0] = 0; /* a */
    mid.extra_inits[0].super_init_param_map[1] = 2; /* name */
    mid.extra_inits[0].super_init_param_map[2] = 3; /* uref */
    mid.extra_inits[0].super_init_target_extra_idx = -1;

    /* Mid.required init(a: Int, name: String, uref: Tag) (overrides Base.init) */
    mid.extra_inits[1].nparams = 3;
    mid.extra_inits[1].params[0] = (CgtParam){ "a",    "a",    cgt_ty_int() };
    mid.extra_inits[1].params[1] = (CgtParam){ "name", "name", cgt_ty_string() };
    mid.extra_inits[1].params[2] = (CgtParam){ "uref", "uref", cgt_ty_class(reg, tag_idx) };
    mid.extra_inits[1].is_public = true;
    mid.extra_inits[1].is_required = true;
    mid.extra_inits[1].is_override = true;
    mid.extra_inits[1].chains_to_super = true;
    mid.extra_inits[1].super_init_nparams = 3;
    mid.extra_inits[1].super_init_param_map[0] = 0;
    mid.extra_inits[1].super_init_param_map[1] = 1;
    mid.extra_inits[1].super_init_param_map[2] = 2;
    mid.extra_inits[1].super_init_target_extra_idx = -1;

    mid.nmethods = 2;
    mid.methods[0] = (CgtMethodDesc){
        .name = "value",
        .ret_ty = cgt_ty_int(),
        .is_public = true,
        .is_override = true,
        .body_kind = CGT_BODY_CUSTOM_CB,
        .custom_cb = emit_override_value,
        .user_ctx = &mid_val_ctx,
    };
    mid.methods[1] = (CgtMethodDesc){
        .name = "midOnly",
        .ret_ty = cgt_ty_int(),
        .is_public = true,
        .body_kind = CGT_BODY_SELF_FIELD_MUL_INT,
        .field_name = "b",
        .imm = 2,
    };
    int mid_idx = cgt_add_class(reg, &mid);

    /* class Leaf: Mid */
    static OverrideCtx leaf_val_ctx;
    leaf_val_ctx.reg = reg;
    leaf_val_ctx.super_idx = mid_idx;
    leaf_val_ctx.own_field_name = "c";

    CgtClassDesc leaf = {0};
    leaf.name = "Leaf";
    leaf.is_public = true;
    leaf.has_super = true;
    leaf.super_class_idx = mid_idx;
    leaf.nfields = 2;
    leaf.fields[0] = (CgtField){ "c",     cgt_ty_int(),    0, true, false, false, 0 };
    leaf.fields[1] = (CgtField){ "extra", cgt_ty_string(), 0, true, false, false, 1 };
    leaf.deinit_inc_global = "gDeinitLog";
    leaf.primary_deinit_inc_delta = 1000;

    leaf.nextra_inits = 2;
    /* Leaf.init(a:b:c:name:extra:uref:) -> chains to Mid.init(a:b:name:uref:) */
    leaf.extra_inits[0].nparams = 6;
    leaf.extra_inits[0].params[0] = (CgtParam){ "a",     "a",     cgt_ty_int() };
    leaf.extra_inits[0].params[1] = (CgtParam){ "b",     "b",     cgt_ty_int() };
    leaf.extra_inits[0].params[2] = (CgtParam){ "c",     "c",     cgt_ty_int() };
    leaf.extra_inits[0].params[3] = (CgtParam){ "name",  "name",  cgt_ty_string() };
    leaf.extra_inits[0].params[4] = (CgtParam){ "extra", "extra", cgt_ty_string() };
    leaf.extra_inits[0].params[5] = (CgtParam){ "uref",  "uref",  cgt_ty_class(reg, tag_idx) };
    leaf.extra_inits[0].is_public = true;
    leaf.extra_inits[0].chains_to_super = true;
    leaf.extra_inits[0].super_init_nparams = 4;
    leaf.extra_inits[0].super_init_param_map[0] = 0; /* a */
    leaf.extra_inits[0].super_init_param_map[1] = 1; /* b */
    leaf.extra_inits[0].super_init_param_map[2] = 3; /* name */
    leaf.extra_inits[0].super_init_param_map[3] = 5; /* uref */
    leaf.extra_inits[0].super_init_target_extra_idx = 0; /* Mid.init(a:b:name:uref:) */

    /* Leaf.required init(a:name:uref:) -> overrides Base.init, chains to Mid.init(a:name:uref:) */
    leaf.extra_inits[1].nparams = 3;
    leaf.extra_inits[1].params[0] = (CgtParam){ "a",    "a",    cgt_ty_int() };
    leaf.extra_inits[1].params[1] = (CgtParam){ "name", "name", cgt_ty_string() };
    leaf.extra_inits[1].params[2] = (CgtParam){ "uref", "uref", cgt_ty_class(reg, tag_idx) };
    leaf.extra_inits[1].is_public = true;
    leaf.extra_inits[1].is_required = true;
    leaf.extra_inits[1].is_override = true;
    leaf.extra_inits[1].chains_to_super = true;
    leaf.extra_inits[1].super_init_nparams = 3;
    leaf.extra_inits[1].super_init_param_map[0] = 0;
    leaf.extra_inits[1].super_init_param_map[1] = 1;
    leaf.extra_inits[1].super_init_param_map[2] = 2;
    leaf.extra_inits[1].super_init_target_extra_idx = 1; /* Mid.required init(a:name:uref:) */

    leaf.nmethods = 1;
    leaf.methods[0] = (CgtMethodDesc){
        .name = "value",
        .ret_ty = cgt_ty_int(),
        .is_public = true,
        .is_override = true,
        .body_kind = CGT_BODY_CUSTOM_CB,
        .custom_cb = emit_override_value,
        .user_ctx = &leaf_val_ctx,
    };
    int leaf_idx = cgt_add_class(reg, &leaf);

    bool ok = true;
    ok = ok && cgt_emit_class(reg, tag_idx);
    ok = ok && cgt_emit_class(reg, rev_child_idx);
    ok = ok && cgt_emit_class(reg, rev_parent_idx);
    ok = ok && cgt_emit_class(reg, base_idx);
    ok = ok && cgt_emit_class(reg, mid_idx);
    ok = ok && cgt_emit_class(reg, leaf_idx);

    /* Dynamic cast helpers */
    ok = ok && cgt_emit_is_class_instance(reg, "_w24e_is_leaf", leaf_idx, true);
    ok = ok && cgt_emit_dynamic_cast_class(reg, "_w24e_as_leaf", leaf_idx, false, true);
    ok = ok && cgt_emit_dynamic_cast_class(reg, "_w24e_force_mid", mid_idx, true, true);

    /* Verify computed hierarchy layout invariants */
    const CgtClassDesc *cb = &reg->classes[base_idx];
    const CgtClassDesc *cm = &reg->classes[mid_idx];
    const CgtClassDesc *cl = &reg->classes[leaf_idx];
    check_true("layout_base_start_16", cb->own_instance_start == 16, "Base.own_instance_start != 16");
    check_true("layout_mid_after_base", cm->own_instance_start >= cb->instance_size, "Mid overlaps Base");
    check_true("layout_leaf_after_mid", cl->own_instance_start >= cm->instance_size, "Leaf overlaps Mid");
    check_true("layout_override_counts", cm->num_overrides == 2 && cl->num_overrides == 2,
               "Expected 2 overrides on Mid and 2 on Leaf");
    check_true("layout_lazy_types",
               cb->fields[8].type.kind == CGT_TY_OPT_INT &&
               cb->fields[9].type.kind == CGT_TY_OPT_STRING &&
               cb->fields[10].type.kind == CGT_TY_OPT_CLASS &&
               cb->fields[11].type.kind == CGT_TY_OPT_DOUBLE &&
               cb->fields[12].type.kind == CGT_TY_OPT_BOOL,
               "Lazy var backing types mismatch");
    check_true("layout_total_fields", cl->total_fields == 16, "Leaf.total_fields != 16");

    if (ok) ok = cg_mod_write_obj(mod, obj_path, CG_PLAT_MACOS);
    cg_mod_free(mod);
    free(mod);
    free(reg);
    return ok;
}

static void run_live_mode(const char *lib_o, const char *opt_flag, const char *tag_name) {
    char dir[256], lib_sw[320], main_sw[320], main_o[320], map_json[320], bin[320];
    char cmd[2048], out[8192];
    snprintf(dir, sizeof(dir), "/tmp/w24e_live_%s_%d", tag_name, (int)getpid());
    snprintf(lib_sw, sizeof(lib_sw), "%s/Lib.swift", dir);
    snprintf(main_sw, sizeof(main_sw), "%s/main.swift", dir);
    snprintf(main_o, sizeof(main_o), "%s/main.o", dir);
    snprintf(map_json, sizeof(map_json), "%s/map.json", dir);
    snprintf(bin, sizeof(bin), "%s/runner", dir);
    snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s", dir, dir);
    assert(system(cmd) == 0);

    write_text(lib_sw,
        "public var gDeinitLog: Int = 0\n"
        "public var gTagDeinits: Int = 0\n"
        "public var gLazyEvals: Int = 0\n"
        "public var gRevOrder: Int = 0\n"
        "public class Tag {\n"
        "    public let id: Int\n"
        "    public init(id: Int) { self.id = id }\n"
        "    deinit { gTagDeinits += 1 }\n"
        "}\n"
        "public class RevChild {\n"
        "    public let id: Int\n"
        "    public init(id: Int) { self.id = id }\n"
        "    deinit { gRevOrder = gRevOrder * 10 + id }\n"
        "}\n"
        "public class RevParent {\n"
        "    public let first: RevChild\n"
        "    public let second: RevChild\n"
        "    public let third: RevChild\n"
        "    public init(first: RevChild, second: RevChild, third: RevChild) {\n"
        "        self.first = first; self.second = second; self.third = third\n"
        "    }\n"
        "}\n"
        "public class Base {\n"
        "    public let a: Int\n"
        "    public var name: String\n"
        "    public var items: [Int]\n"
        "    public var map: [String: Int]\n"
        "    public var cb: (() -> Int)?\n"
        "    public weak var wref: Tag?\n"
        "    public unowned var uref: Tag\n"
        "    public var strongRef: Tag?\n"
        "    public lazy var computed: Int = { gLazyEvals += 1; return self.a * 10 }()\n"
        "    public lazy var lazyLabel: String = { gLazyEvals += 1; return \"lazy-string-heap-allocated-01234567\" }()\n"
        "    public lazy var lazyTag: Tag = { gLazyEvals += 1; return Tag(id: self.a + 100) }()\n"
        "    public lazy var lazyDouble: Double = 3.25\n"
        "    public lazy var lazyBool: Bool = true\n"
        "    public required init(a: Int, name: String, uref: Tag) {\n"
        "        self.a = a; self.name = name; self.items = []; self.map = [:]\n"
        "        self.cb = nil; self.wref = nil; self.uref = uref; self.strongRef = nil\n"
        "    }\n"
        "    public convenience init(simple: Int, uref: Tag) {\n"
        "        self.init(a: simple, name: \"conv\", uref: uref)\n"
        "    }\n"
        "    public func value() -> Int { return self.a }\n"
        "    deinit { gDeinitLog += 10 }\n"
        "}\n"
        "public class Mid: Base {\n"
        "    public var b: Int\n"
        "    public init(a: Int, b: Int, name: String, uref: Tag) {\n"
        "        self.b = b; super.init(a: a, name: name, uref: uref)\n"
        "    }\n"
        "    public required init(a: Int, name: String, uref: Tag) {\n"
        "        self.b = 0; super.init(a: a, name: name, uref: uref)\n"
        "    }\n"
        "    public override func value() -> Int { return super.value() + self.b }\n"
        "    public func midOnly() -> Int { return self.b * 2 }\n"
        "    deinit { gDeinitLog += 100 }\n"
        "}\n"
        "public class Leaf: Mid {\n"
        "    public var c: Int\n"
        "    public var extra: String\n"
        "    public init(a: Int, b: Int, c: Int, name: String, extra: String, uref: Tag) {\n"
        "        self.c = c; self.extra = extra; super.init(a: a, b: b, name: name, uref: uref)\n"
        "    }\n"
        "    public required init(a: Int, name: String, uref: Tag) {\n"
        "        self.c = 0; self.extra = \"\"; super.init(a: a, name: name, uref: uref)\n"
        "    }\n"
        "    public override func value() -> Int { return super.value() + self.c }\n"
        "    deinit { gDeinitLog += 1000 }\n"
        "}\n"
    );

    write_text(main_sw,
        "@_silgen_name(\"w24e_is_leaf\") func w24eIsLeaf(_ x: Base) -> Bool\n"
        "@_silgen_name(\"w24e_as_leaf\") func w24eAsLeaf(_ x: Base) -> Leaf?\n"
        "@_silgen_name(\"w24e_force_mid\") func w24eForceMid(_ x: Base) -> Mid\n"
        "@inline(never) func testHierarchy() {\n"
        "    let owner = Tag(id: 99)\n"
        "    do {\n"
        "        let b = Base(a: 10, name: \"root\", uref: owner)\n"
        "        let m = Mid(a: 10, b: 20, name: \"mid\", uref: owner)\n"
        "        let l = Leaf(a: 10, b: 20, c: 30, name: \"leaf\", extra: \"extra-heap-string-0123456789\", uref: owner)\n"
        "        let upM: Base = m\n"
        "        let upL: Base = l\n"
        "        print(\"vals:\\(b.value()):\\(upM.value()):\\(upL.value()):\\(m.midOnly())\")\n"
        "        print(\"fields:\\(l.a):\\(l.b):\\(l.c):\\(l.name):\\(l.extra.count)\")\n"
        "        print(\"cast_swift:\\(upM is Leaf):\\(upL is Leaf):\\((upL as? Leaf)?.c ?? -1):\\((upM as! Mid).b)\")\n"
        "        print(\"cast_helper:\\(w24eIsLeaf(upM)):\\(w24eIsLeaf(upL)):\\(w24eAsLeaf(upL)?.c ?? -1):\\(w24eForceMid(upL).b)\")\n"
        "        // Convenience init delegation\n"
        "        let convBase = Base(simple: 7, uref: owner)\n"
        "        print(\"conv:\\(w24eIsLeaf(convBase)):\\(convBase.name):\\(convBase.value())\")\n"
        "        // Required init via metatype\n"
        "        let meta: Base.Type = Leaf.self\n"
        "        let metaObj = meta.init(a: 5, name: \"meta\", uref: owner)\n"
        "        print(\"req_meta:\\(metaObj is Leaf):\\(metaObj.name):\\(metaObj.value())\")\n"
        "    }\n"
        "    // Expected deinit log: Base(10) + Mid(110) + Leaf(1110) + convLeaf(1110) + metaObj(1110) = 3450\n"
        "    print(\"hier_deinit:\\(gDeinitLog)\")\n"
        "}\n"
        "@inline(never) func testLazyVars() {\n"
        "    gLazyEvals = 0\n"
        "    let owner = Tag(id: 7)\n"
        "    do {\n"
        "        let l = Leaf(a: 6, b: 2, c: 3, name: \"lz\", extra: \"ex\", uref: owner)\n"
        "        let e0 = gLazyEvals\n"
        "        let v1 = l.computed\n"
        "        let v2 = l.computed\n"
        "        let e1 = gLazyEvals\n"
        "        l.computed += 5\n"
        "        let s1 = l.lazyLabel\n"
        "        let s2 = l.lazyLabel\n"
        "        let t1 = l.lazyTag\n"
        "        let t2 = l.lazyTag\n"
        "        print(\"lazy:\\(e0):\\(v1):\\(v2):\\(e1):\\(l.computed):\\(s1 == s2):\\(s1.count):\\(t1.id):\\(t1 === t2):\\(l.lazyDouble):\\(l.lazyBool):\\(gLazyEvals)\")\n"
        "    }\n"
        "    print(\"lazy_tags:\\(gTagDeinits)\")\n"
        "}\n"
        "@inline(never) func testReverseOrderDeinit() {\n"
        "    gRevOrder = 0\n"
        "    do {\n"
        "        let c1 = RevChild(id: 1)\n"
        "        let c2 = RevChild(id: 2)\n"
        "        let c3 = RevChild(id: 3)\n"
        "        let _ = RevParent(first: c1, second: c2, third: c3)\n"
        "    }\n"
        "    print(\"rev_order:\\(gRevOrder)\")\n"
        "}\n"
        "@inline(never) func testArcStress1000() {\n"
        "    let beforeLog = gDeinitLog\n"
        "    let beforeTags = gTagDeinits\n"
        "    var checksum = 0\n"
        "    for i in 0..<1000 {\n"
        "        let strong = Tag(id: i)\n"
        "        let weakTarget = Tag(id: i + 10000)\n"
        "        let captured = Tag(id: i + 20000)\n"
        "        let l = Leaf(a: i, b: 2, c: 3, name: \"heap-name-0123456789abcdef-\\(i)\", extra: \"heap-extra-0123456789abcdef-\\(i)\", uref: strong)\n"
        "        l.strongRef = strong\n"
        "        l.wref = weakTarget\n"
        "        l.items = [i, i + 1, i + 2, i + 3]\n"
        "        l.map = [\"k\": i, \"m\": i + 7]\n"
        "        l.cb = { captured.id + i }\n"
        "        if i % 4 == 0 {\n"
        "            checksum &+= l.lazyLabel.count\n"
        "            checksum &+= l.lazyTag.id\n"
        "        }\n"
        "        checksum &+= l.value()\n"
        "        checksum &+= (l.cb?() ?? 0)\n"
        "        checksum &+= (l.wref?.id ?? 0)\n"
        "    }\n"
        "    // Each iter: 1 Leaf(1110), 3 Tags (+ 1 lazyTag every 4th iter = 250) => 3250 Tags\n"
        "    print(\"stress:\\(gDeinitLog - beforeLog):\\(gTagDeinits - beforeTags):\\(checksum > 0)\")\n"
        "}\n"
        "@main enum App {\n"
        "    static func main() {\n"
        "        testHierarchy()\n"
        "        testLazyVars()\n"
        "        testReverseOrderDeinit()\n"
        "        testArcStress1000()\n"
        "    }\n"
        "}\n"
    );

    char map_body[1024];
    snprintf(map_body, sizeof(map_body),
        "{\"%s\":{\"object\":\"%s\"},\"%s\":{\"object\":\"%s/ignL.o\"}}\n",
        main_sw, main_o, lib_sw, dir);
    write_text(map_json, map_body);

    snprintf(cmd, sizeof(cmd),
        "xcrun swiftc -parse-as-library -module-name Wave24E -c %s -output-file-map %s %s %s 2>&1 && "
        "xcrun swiftc %s %s -o %s 2>&1 && timeout 10 %s 2>&1",
        opt_flag, map_json, main_sw, lib_sw, lib_o, main_o, bin, bin);
    int rc = run_cmd_capture(cmd, out, sizeof(out));
    const char *expected =
        "vals:10:30:60:40\n"
        "fields:10:20:30:leaf:28\n"
        "cast_swift:false:true:30:20\n"
        "cast_helper:false:true:30:20\n"
        "conv:false:conv:7\n"
        "req_meta:true:meta:5\n"
        "hier_deinit:2350\n"
        "lazy:0:60:60:1:65:true:35:106:true:3.25:true:3\n"
        "lazy_tags:2\n"
        "rev_order:321\n"
        "stress:1110000:3250:true\n";

    char tname[64];
    snprintf(tname, sizeof(tname), "live_swiftc_%s", tag_name);
    if (rc != 0 || strcmp(out, expected) != 0) {
        printf("[FAIL] %s (rc=%d)\n--- expected ---\n%s--- got ---\n%s\n", tname, rc, expected, out);
        g_fail++;
    } else {
        check_true(tname, true, NULL);
    }

    if (rc == 0) {
        char lk_out[8192];
        snprintf(cmd, sizeof(cmd), "timeout 10 leaks -atExit -- %s 2>&1", bin);
        int lrc = run_cmd_capture(cmd, lk_out, sizeof(lk_out));
        bool zero_leaks = (strstr(lk_out, "0 leaks for 0 total leaked bytes") != NULL);
        snprintf(tname, sizeof(tname), "leaks_zero_%s", tag_name);
        check_true(tname, lrc == 0 && zero_leaks, lk_out);
    }

    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    (void)system(cmd);
}

int main(void) {
    test_mangling_and_layout();
    char obj_path[256];
    snprintf(obj_path, sizeof(obj_path), "/tmp/w24e_mod_%d.o", (int)getpid());
    bool emitted = emit_wave24e_module(obj_path);
    check_true("emit_wave24e_obj", emitted, "emit_wave24e_module failed");
    if (emitted) {
        run_live_mode(obj_path, "-Onone", "Onone");
        run_live_mode(obj_path, "-O", "O");
        unlink(obj_path);
    }
    printf("\n=== test_wave24e: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
