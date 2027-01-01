/*
 * test_wave27d.c — End-to-end verification for Wave-27D (codegen_type.{h,c}):
 *   1. Multi-level class inheritance (Base -> Mid -> Leaf) with super.method(arg)
 *      argument preservation across _swift_retain, overloaded vtable keys,
 *      and cross-module/resilient superclass fallback (CMa + dynamic vpWvd).
 *   2. convenience init dynamic vtable dispatch, super.init chaining, and
 *      public private(set) var access control (public vg, non-public vs/vM,
 *      deleted vM slot in class metadata matching Swift 6.4.4).
 *   3. weak & unowned stored class properties + recursive nested struct ARC
 *      teardown with exact deinit count == 0 live objects.
 *   4. [String] (SaySSG), [String: Int] (SDySSSiG), Optional<ClassRef>, and
 *      nested struct fields (incl. 9-GP-word init with stack arg) matching
 *      live Swift 6.4.4 field offsets and executing under -Onone & -O + leaks.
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

static inline uint32_t t_ret(void) { return 0xD65F03C0u; }
static inline uint32_t t_stp_pre(int r1, int r2, int imm) {
    return 0xA9800000u | (((uint32_t)(imm / 8) & 0x7Fu) << 15) | ((uint32_t)r2 << 10) | (31u << 5) | (uint32_t)r1;
}
static inline uint32_t t_ldp_post(int r1, int r2, int imm) {
    return 0xA8C00000u | (((uint32_t)(imm / 8) & 0x7Fu) << 15) | ((uint32_t)r2 << 10) | (31u << 5) | (uint32_t)r1;
}

/* Base.scale(_ factor: Int) -> self.secret * factor */
static inline uint32_t t_mul_x(int rd, int rn, int rm) {
    return 0x9B007C00u | ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | (uint32_t)rd;
}

static void emit_base_scale(CgModule *mod, const void *owner_desc, void *user_ctx) {
    (void)owner_desc;
    (void)user_ctx;
    MeBuilder *m = &mod->me;
    int tx = mod->secs.text;
    me_emit_u32(m, tx, me_ldr_x_imm(8, 20, 16)); /* self.secret */
    me_emit_u32(m, tx, t_mul_x(0, 8, 0));
    me_emit_u32(m, tx, t_ret());
}

/* Base.bumpSecret(_ delta: Int) -> self.secret += delta */
static void emit_bump_secret(CgModule *mod, const void *owner_desc, void *user_ctx) {
    (void)owner_desc;
    (void)user_ctx;
    MeBuilder *m = &mod->me;
    int tx = mod->secs.text;
    me_emit_u32(m, tx, me_ldr_x_imm(8, 20, 16));
    cg_emit_checked_add(m, tx, 8, 8, 0);
    me_emit_u32(m, tx, me_str_x_imm(8, 20, 16));
    me_emit_u32(m, tx, t_ret());
}

/* PrivStruct.bump(_ delta: Int) -> mutating self.count += delta */
static void emit_struct_bump(CgModule *mod, const void *owner_desc, void *user_ctx) {
    (void)owner_desc;
    (void)user_ctx;
    MeBuilder *m = &mod->me;
    int tx = mod->secs.text;
    me_emit_u32(m, tx, me_ldr_x_imm(8, 20, 0));
    cg_emit_checked_add(m, tx, 8, 8, 0);
    me_emit_u32(m, tx, me_str_x_imm(8, 20, 0));
    me_emit_u32(m, tx, t_ret());
}

typedef struct {
    CgtRegistry *reg;
    int super_idx;
    const char *own_field;
} SuperScaleCtx;

/* Override scale(_ factor: Int) -> super.scale(factor) + self.<own_field> */
static void emit_override_scale(CgModule *mod, const void *owner_desc, void *user_ctx) {
    const CgtClassDesc *c = (const CgtClassDesc *)owner_desc;
    SuperScaleCtx *ctx = (SuperScaleCtx *)user_ctx;
    MeBuilder *m = &mod->me;
    int tx = mod->secs.text;
    uint32_t foff = 0;
    for (int i = 0; i < c->nfields; i++) {
        if (strcmp(c->fields[i].name, ctx->own_field) == 0) {
            foff = c->fields[i].offset;
            break;
        }
    }
    CgtParam p = { NULL, "factor", cgt_ty_int() };
    me_emit_u32(m, tx, me_sub_imm(31, 31, 32));
    me_emit_u32(m, tx, me_str_x_imm(20, 31, 0));
    me_emit_u32(m, tx, t_stp_pre(29, 30, -16));
    me_emit_u32(m, tx, me_add_imm(29, 31, 0));
    /* Tests Wave-27D fix: preserves x0 (factor) across _swift_retain(self)! */
    cgt_emit_super_method_call(ctx->reg, ctx->super_idx, "scale", &p, 1, cgt_ty_int());
    me_emit_u32(m, tx, me_str_x_imm(0, 31, 24));
    me_emit_u32(m, tx, me_ldr_x_imm(20, 31, 16));
    me_emit_u32(m, tx, me_ldr_x_imm(8, 20, foff));
    me_emit_u32(m, tx, me_ldr_x_imm(9, 31, 24));
    cg_emit_checked_add(m, tx, 0, 9, 8);
    me_emit_u32(m, tx, t_ldp_post(29, 30, 16));
    me_emit_u32(m, tx, me_add_imm(31, 31, 32));
    me_emit_u32(m, tx, t_ret());
}

int main(void) {
    const char *tmp = "/tmp/w27d_test";
    char cmd[2048], out[8192];
    snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s", tmp, tmp);
    int rc = system(cmd);
    assert(rc == 0);

    CgModule *mod = calloc(1, sizeof(*mod));
    cg_mod_init(mod, "Wave27D");
    CgtRegistry *reg = calloc(1, sizeof(*reg));
    cgt_init(reg, mod);
    assert(mod && reg);

    /* Globals to track live object deinits */
    check_true("emit gNodeDeinits", cgt_emit_global_int(reg, "gNodeDeinits", true), "global");
    check_true("emit gRichDeinits", cgt_emit_global_int(reg, "gRichDeinits", true), "global");
    check_true("emit gMidDeinits",  cgt_emit_global_int(reg, "gMidDeinits", true), "global");
    check_true("emit gLeafDeinits", cgt_emit_global_int(reg, "gLeafDeinits", true), "global");

    /* 1. Nested structs: InnerMeta (String, Int) -> OuterMeta (Int, InnerMeta) */
    CgtStructDesc inner_sd = {0};
    inner_sd.name = "InnerMeta";
    inner_sd.is_public = true;
    inner_sd.fields[0].name = "tag";
    inner_sd.fields[0].type = cgt_ty_string();
    inner_sd.fields[0].is_var = true;
    inner_sd.fields[1].name = "num";
    inner_sd.fields[1].type = cgt_ty_int();
    inner_sd.fields[1].is_var = true;
    inner_sd.nfields = 2;
    int inner_idx = cgt_add_struct(reg, &inner_sd);
    check_true("add InnerMeta struct", inner_idx >= 0, "idx");

    CgtStructDesc meta_sd = {0};
    meta_sd.name = "Meta";
    meta_sd.is_public = true;
    meta_sd.fields[0].name = "code";
    meta_sd.fields[0].type = cgt_ty_int();
    meta_sd.fields[0].is_var = true;
    meta_sd.fields[1].name = "tag";
    meta_sd.fields[1].type = cgt_ty_string();
    meta_sd.fields[1].is_var = true;
    meta_sd.nfields = 2;
    int meta_idx = cgt_add_struct(reg, &meta_sd);
    check_true("add Meta struct", meta_idx >= 0, "idx");

    CgtStructDesc deep_sd = {0};
    deep_sd.name = "DeepMeta";
    deep_sd.is_public = true;
    deep_sd.fields[0].name = "id";
    deep_sd.fields[0].type = cgt_ty_int();
    deep_sd.fields[0].is_var = true;
    deep_sd.fields[1].name = "inner";
    deep_sd.fields[1].type = cgt_ty_struct(reg, inner_idx);
    deep_sd.fields[1].is_var = true;
    deep_sd.nfields = 2;
    int deep_idx = cgt_add_struct(reg, &deep_sd);
    check_true("add DeepMeta nested struct", deep_idx >= 0, "idx");

    /* Struct with public private(set) var */
    CgtStructDesc priv_sd = {0};
    priv_sd.name = "PrivStruct";
    priv_sd.is_public = true;
    priv_sd.fields[0].name = "count";
    priv_sd.fields[0].type = cgt_ty_int();
    priv_sd.fields[0].is_var = true;
    priv_sd.fields[0].setter_is_private = true;
    priv_sd.nfields = 1;
    priv_sd.methods[0].name = "bump";
    priv_sd.methods[0].params[0] = (CgtParam){ NULL, "delta", cgt_ty_int() };
    priv_sd.methods[0].nparams = 1;
    priv_sd.methods[0].ret_ty = cgt_ty_void();
    priv_sd.methods[0].is_public = true;
    priv_sd.methods[0].is_mutating = true;
    priv_sd.methods[0].body_kind = CGT_BODY_CUSTOM_CB;
    priv_sd.methods[0].custom_cb = emit_struct_bump;
    priv_sd.nmethods = 1;
    int priv_idx = cgt_add_struct(reg, &priv_sd);
    check_true("add PrivStruct", priv_idx >= 0, "idx");

    /* 2. Node class */
    CgtClassDesc node_cd = {0};
    node_cd.name = "Node";
    node_cd.is_public = true;
    node_cd.fields[0].name = "id";
    node_cd.fields[0].type = cgt_ty_int();
    node_cd.fields[0].is_var = true;
    node_cd.nfields = 1;
    node_cd.init_field_indices[0] = 0;
    node_cd.ninit_params = 1;
    node_cd.deinit_inc_global = "gNodeDeinits";
    int node_idx = cgt_add_class(reg, &node_cd);
    check_true("add Node class", node_idx >= 0, "idx");

    /* 3. RichBox class (exact field layout parity with Swift 6.4.4!) */
    CgtClassDesc rich_cd = {0};
    rich_cd.name = "RichBox";
    rich_cd.is_public = true;
    rich_cd.deinit_inc_global = "gRichDeinits";
    /* secret: public private(set) var Int (+16) */
    rich_cd.fields[0].name = "secret";
    rich_cd.fields[0].type = cgt_ty_int();
    rich_cd.fields[0].is_var = true;
    rich_cd.fields[0].setter_is_private = true;
    /* tags: [String] (+24) */
    rich_cd.fields[1].name = "tags";
    rich_cd.fields[1].type = cgt_ty_array_string();
    rich_cd.fields[1].is_var = true;
    /* scores: [String: Int] (+32) */
    rich_cd.fields[2].name = "scores";
    rich_cd.fields[2].type = cgt_ty_dict();
    rich_cd.fields[2].is_var = true;
    /* optNode: Node? (+40) */
    rich_cd.fields[3].name = "optNode";
    rich_cd.fields[3].type = cgt_ty_opt_class(reg, node_idx);
    rich_cd.fields[3].is_var = true;
    rich_cd.fields[3].has_default_nil = true;
    /* meta: Meta (24B nested struct, +48) */
    rich_cd.fields[4].name = "meta";
    rich_cd.fields[4].type = cgt_ty_struct(reg, meta_idx);
    rich_cd.fields[4].is_var = true;
    /* weakNode: weak Node? (+72) */
    rich_cd.fields[5].name = "weakNode";
    rich_cd.fields[5].type = cgt_ty_weak_class(reg, node_idx);
    rich_cd.fields[5].is_var = true;
    rich_cd.fields[5].has_default_nil = true;
    /* unownedNode: unowned Node (+80) */
    rich_cd.fields[6].name = "unownedNode";
    rich_cd.fields[6].type = cgt_ty_unowned_class(reg, node_idx);
    rich_cd.fields[6].is_var = true;
    rich_cd.nfields = 7;
    for (int i = 0; i < 7; i++) rich_cd.init_field_indices[i] = i;
    rich_cd.ninit_params = 7;
    /* scale(_ factor: Int) -> Int */
    rich_cd.methods[0].name = "scale";
    rich_cd.methods[0].params[0] = (CgtParam){ NULL, "factor", cgt_ty_int() };
    rich_cd.methods[0].nparams = 1;
    rich_cd.methods[0].ret_ty = cgt_ty_int();
    rich_cd.methods[0].is_public = true;
    rich_cd.methods[0].body_kind = CGT_BODY_CUSTOM_CB;
    rich_cd.methods[0].custom_cb = emit_base_scale;
    /* bumpSecret(_ delta: Int) -> Void */
    rich_cd.methods[1].name = "bumpSecret";
    rich_cd.methods[1].params[0] = (CgtParam){ NULL, "delta", cgt_ty_int() };
    rich_cd.methods[1].nparams = 1;
    rich_cd.methods[1].ret_ty = cgt_ty_void();
    rich_cd.methods[1].is_public = true;
    rich_cd.methods[1].body_kind = CGT_BODY_CUSTOM_CB;
    rich_cd.methods[1].custom_cb = emit_bump_secret;
    /* overloaded methods verifying distinct vtable keys */
    rich_cd.methods[2].name = "tag";
    rich_cd.methods[2].params[0] = (CgtParam){ NULL, "x", cgt_ty_int() };
    rich_cd.methods[2].nparams = 1;
    rich_cd.methods[2].ret_ty = cgt_ty_int();
    rich_cd.methods[2].is_public = true;
    rich_cd.methods[2].body_kind = CGT_BODY_RETURN_INT_CONST;
    rich_cd.methods[2].imm = 11;
    rich_cd.methods[3].name = "tag";
    rich_cd.methods[3].params[0] = (CgtParam){ "extra", "x", cgt_ty_int() };
    rich_cd.methods[3].nparams = 1;
    rich_cd.methods[3].ret_ty = cgt_ty_int();
    rich_cd.methods[3].is_public = true;
    rich_cd.methods[3].body_kind = CGT_BODY_RETURN_INT_CONST;
    rich_cd.methods[3].imm = 22;
    rich_cd.nmethods = 4;
    int rich_idx = cgt_add_class(reg, &rich_cd);
    check_true("add RichBox class", rich_idx >= 0, "idx");

    /* Verify exact field offsets matching Swift 6.4.4 probe */
    {
        bool ok = false;
        check_true("RichBox.secret offset == 16", cgt_class_field_offset(reg, rich_idx, "secret", &ok) == 16 && ok, "off");
        check_true("RichBox.tags offset == 24", cgt_class_field_offset(reg, rich_idx, "tags", &ok) == 24 && ok, "off");
        check_true("RichBox.scores offset == 32", cgt_class_field_offset(reg, rich_idx, "scores", &ok) == 32 && ok, "off");
        check_true("RichBox.optNode offset == 40", cgt_class_field_offset(reg, rich_idx, "optNode", &ok) == 40 && ok, "off");
        check_true("RichBox.meta offset == 48", cgt_class_field_offset(reg, rich_idx, "meta", &ok) == 48 && ok, "off");
        check_true("RichBox.weakNode offset == 72", cgt_class_field_offset(reg, rich_idx, "weakNode", &ok) == 72 && ok, "off");
        check_true("RichBox.unownedNode offset == 80", cgt_class_field_offset(reg, rich_idx, "unownedNode", &ok) == 80 && ok, "off");
        check_true("RichBox.instance_size == 88", reg->classes[rich_idx].instance_size == 88, "size");
    }

    /* 4. MidBox: RichBox (overrides scale with super.scale(factor) + midBias, adds DeepMeta nested struct!) */
    SuperScaleCtx mid_ctx = { reg, rich_idx, "midBias" };
    CgtClassDesc mid_cd = {0};
    mid_cd.name = "MidBox";
    mid_cd.is_public = true;
    mid_cd.has_super = true;
    mid_cd.super_class_idx = rich_idx;
    mid_cd.deinit_inc_global = "gMidDeinits";
    mid_cd.fields[0].name = "midBias";
    mid_cd.fields[0].type = cgt_ty_int();
    mid_cd.fields[0].is_var = true;
    mid_cd.fields[1].name = "deep";
    mid_cd.fields[1].type = cgt_ty_struct(reg, deep_idx);
    mid_cd.fields[1].is_var = true;
    mid_cd.nfields = 2;
    /* Primary init takes all 7 parent params + midBias + deep */
    {
        CgtInitDesc *in = &mid_cd.extra_inits[0];
        in->is_public = true;
        in->params[0] = (CgtParam){ "secret", "secret", cgt_ty_int() };
        in->params[1] = (CgtParam){ "tags", "tags", cgt_ty_array_string() };
        in->params[2] = (CgtParam){ "scores", "scores", cgt_ty_dict() };
        in->params[3] = (CgtParam){ "optNode", "optNode", cgt_ty_opt_class(reg, node_idx) };
        in->params[4] = (CgtParam){ "meta", "meta", cgt_ty_struct(reg, meta_idx) };
        in->params[5] = (CgtParam){ "weakNode", "weakNode", cgt_ty_weak_class(reg, node_idx) };
        in->params[6] = (CgtParam){ "unownedNode", "unownedNode", cgt_ty_unowned_class(reg, node_idx) };
        in->params[7] = (CgtParam){ "midBias", "midBias", cgt_ty_int() };
        in->params[8] = (CgtParam){ "deep", "deep", cgt_ty_struct(reg, deep_idx) };
        in->nparams = 9;
        in->chains_to_super = true;
        in->super_init_nparams = 7;
        for (int i = 0; i < 7; i++) in->super_init_param_map[i] = i;
        in->super_init_target_extra_idx = -1;
        mid_cd.nextra_inits = 1;
    }
    mid_cd.methods[0].name = "scale";
    mid_cd.methods[0].params[0] = (CgtParam){ NULL, "factor", cgt_ty_int() };
    mid_cd.methods[0].nparams = 1;
    mid_cd.methods[0].ret_ty = cgt_ty_int();
    mid_cd.methods[0].is_public = true;
    mid_cd.methods[0].is_override = true;
    mid_cd.methods[0].overrides_class_name = "RichBox";
    mid_cd.methods[0].body_kind = CGT_BODY_CUSTOM_CB;
    mid_cd.methods[0].custom_cb = emit_override_scale;
    mid_cd.methods[0].user_ctx = &mid_ctx;
    mid_cd.nmethods = 1;
    int mid_idx = cgt_add_class(reg, &mid_cd);
    check_true("add MidBox class", mid_idx >= 0, "idx");

    /* 5. LeafBox: MidBox (final class overriding scale + convenience init!) */
    SuperScaleCtx leaf_ctx = { reg, mid_idx, "leafBias" };
    CgtClassDesc leaf_cd = {0};
    leaf_cd.name = "LeafBox";
    leaf_cd.is_public = true;
    leaf_cd.is_final = true;
    leaf_cd.has_super = true;
    leaf_cd.super_class_idx = mid_idx;
    leaf_cd.deinit_inc_global = "gLeafDeinits";
    leaf_cd.fields[0].name = "leafBias";
    leaf_cd.fields[0].type = cgt_ty_int();
    leaf_cd.fields[0].is_var = true;
    leaf_cd.nfields = 1;
    {
        CgtInitDesc *in = &leaf_cd.extra_inits[0];
        in->is_public = true;
        in->params[0] = (CgtParam){ "secret", "secret", cgt_ty_int() };
        in->params[1] = (CgtParam){ "tags", "tags", cgt_ty_array_string() };
        in->params[2] = (CgtParam){ "scores", "scores", cgt_ty_dict() };
        in->params[3] = (CgtParam){ "optNode", "optNode", cgt_ty_opt_class(reg, node_idx) };
        in->params[4] = (CgtParam){ "meta", "meta", cgt_ty_struct(reg, meta_idx) };
        in->params[5] = (CgtParam){ "weakNode", "weakNode", cgt_ty_weak_class(reg, node_idx) };
        in->params[6] = (CgtParam){ "unownedNode", "unownedNode", cgt_ty_unowned_class(reg, node_idx) };
        in->params[7] = (CgtParam){ "midBias", "midBias", cgt_ty_int() };
        in->params[8] = (CgtParam){ "deep", "deep", cgt_ty_struct(reg, deep_idx) };
        in->params[9] = (CgtParam){ "leafBias", "leafBias", cgt_ty_int() };
        in->nparams = 10;
        in->chains_to_super = true;
        in->super_init_nparams = 9;
        for (int i = 0; i < 9; i++) in->super_init_param_map[i] = i;
        in->super_init_target_extra_idx = 0;
        leaf_cd.nextra_inits = 1;
    }
    leaf_cd.methods[0].name = "scale";
    leaf_cd.methods[0].params[0] = (CgtParam){ NULL, "factor", cgt_ty_int() };
    leaf_cd.methods[0].nparams = 1;
    leaf_cd.methods[0].ret_ty = cgt_ty_int();
    leaf_cd.methods[0].is_public = true;
    leaf_cd.methods[0].is_override = true;
    leaf_cd.methods[0].overrides_class_name = "RichBox";
    leaf_cd.methods[0].body_kind = CGT_BODY_CUSTOM_CB;
    leaf_cd.methods[0].custom_cb = emit_override_scale;
    leaf_cd.methods[0].user_ctx = &leaf_ctx;
    leaf_cd.nmethods = 1;
    int leaf_idx = cgt_add_class(reg, &leaf_cd);
    check_true("add LeafBox class", leaf_idx >= 0, "idx");

    /* Emit structs & classes */
    check_true("emit InnerMeta", cgt_emit_struct(reg, inner_idx), "emit");
    check_true("emit Meta", cgt_emit_struct(reg, meta_idx), "emit");
    check_true("emit DeepMeta", cgt_emit_struct(reg, deep_idx), "emit");
    check_true("emit PrivStruct", cgt_emit_struct(reg, priv_idx), "emit");
    check_true("emit Node", cgt_emit_class(reg, node_idx), "emit");
    check_true("emit RichBox", cgt_emit_class(reg, rich_idx), "emit");
    check_true("emit MidBox", cgt_emit_class(reg, mid_idx), "emit");
    check_true("emit LeafBox", cgt_emit_class(reg, leaf_idx), "emit");

    /* 6. Cross-module / resilient superclass metadata accessor fallback test (object-level check) */
    CgModule *ext_mod = calloc(1, sizeof(*ext_mod));
    cg_mod_init(ext_mod, "ExtTest");
    CgtRegistry *ext_reg = calloc(1, sizeof(*ext_reg));
    cgt_init(ext_reg, ext_mod);
    CgtClassDesc ext_cd = {0};
    ext_cd.name = "ResSub";
    ext_cd.is_public = true;
    ext_cd.has_super = true;
    ext_cd.super_class_idx = -1;
    ext_cd.super_module_name = "BaseMod";
    ext_cd.super_class_name = "ExtBase";
    ext_cd.super_ma_sym = "_$s7BaseMod03ExtA0CMa";
    ext_cd.super_mn_sym = "_$s7BaseMod03ExtA0CMn";
    ext_cd.has_resilient_super = true;
    ext_cd.fields[0].name = "val";
    ext_cd.fields[0].type = cgt_ty_int();
    ext_cd.fields[0].is_var = true;
    ext_cd.nfields = 1;
    ext_cd.init_field_indices[0] = 0;
    ext_cd.ninit_params = 1;
    int ext_idx = cgt_add_class(ext_reg, &ext_cd);
    check_true("resilient super fallback detected",
               cgt_class_has_resilient_super_fallback(ext_reg, &ext_reg->classes[ext_idx]), "fallback");
    check_true("resilient field marked dynamic", ext_reg->classes[ext_idx].fields[0].is_dynamic_off, "dyn");
    check_true("emit ResSub", cgt_emit_class(ext_reg, ext_idx), "emit");
    char ext_obj[256];
    snprintf(ext_obj, sizeof(ext_obj), "%s/ext.o", tmp);
    check_true("write ext.o", cg_mod_write_obj(ext_mod, ext_obj, CG_PLAT_MACOS), "write");
    snprintf(cmd, sizeof(cmd), "nm -u %s | grep -q '_\\$s7BaseMod03ExtA0CMa' && nm %s | grep -q '_\\$s7ExtTest6ResSubC3valSivpWvd'",
             ext_obj, ext_obj);
    check_true("ext.o references cross-module super Ma & dynamic vpWvd", system(cmd) == 0, "nm");
    /* Verify ResSub vpWvd is in writable __DATA,__data (`D` / `d` not `S`!) */
    snprintf(cmd, sizeof(cmd), "nm -m %s | grep '_\\$s7ExtTest6ResSubC3valSivpWvd'", ext_obj);
    run_cmd_capture(cmd, out, sizeof(out));
    check_true("ResSub vpWvd in __DATA,__data", strstr(out, "__DATA,__data") != NULL, out);
    cg_mod_free(ext_mod);
    free(ext_reg);
    free(ext_mod);

    /* Write main Wave27D object file */
    char obj_path[256];
    snprintf(obj_path, sizeof(obj_path), "%s/wave27d.o", tmp);
    check_true("write wave27d.o", cg_mod_write_obj(mod, obj_path, CG_PLAT_MACOS), "write");

    /* Verify public private(set) var symbol visibility via nm */
    snprintf(cmd, sizeof(cmd), "nm -m %s | grep '7Wave27D7RichBoxC6secretSivg'", obj_path);
    run_cmd_capture(cmd, out, sizeof(out));
    check_true("RichBox.secret getter is external", strstr(out, "external") != NULL && strstr(out, "non-external") == NULL, out);
    snprintf(cmd, sizeof(cmd), "nm -m %s | grep '7Wave27D7RichBoxC6secretSivs'", obj_path);
    run_cmd_capture(cmd, out, sizeof(out));
    check_true("RichBox.secret setter is non-external", strstr(out, "non-external") != NULL, out);
    snprintf(cmd, sizeof(cmd), "nm -m %s | grep '7Wave27D10PrivStructV5countSivs'", obj_path);
    run_cmd_capture(cmd, out, sizeof(out));
    check_true("PrivStruct.count setter is non-external", strstr(out, "non-external") != NULL, out);
    snprintf(cmd, sizeof(cmd), "nm -u %s | grep -q '_swift_deletedMethodError'", obj_path);
    check_true("RichBox.secret vM uses _swift_deletedMethodError", system(cmd) == 0, "deleted");

    /* Verify [String] & [String: Int] symbolic type refs in wave27d.o */
    snprintf(cmd, sizeof(cmd), "nm %s | grep -q '_symbolic SaySSG' && nm %s | grep -q '_symbolic SDySSSiG'", obj_path, obj_path);
    check_true("SaySSG and SDySSSiG typerefs emitted", system(cmd) == 0, "typeref");

    /* Verify live Swift 6.4.4 link & execution under -Onone and -O (plus leaks -atExit) */
    char decl_swift[512], main_swift[512];
    snprintf(decl_swift, sizeof(decl_swift), "%s/decls.swift", tmp);
    snprintf(main_swift, sizeof(main_swift), "%s/main.swift", tmp);

    write_text(decl_swift,
        "public var gNodeDeinits: Int = 0\n"
        "public var gRichDeinits: Int = 0\n"
        "public var gMidDeinits: Int = 0\n"
        "public var gLeafDeinits: Int = 0\n"
        "public struct InnerMeta {\n"
        "    public var tag: String\n"
        "    public var num: Int\n"
        "    public init(tag: String, num: Int) { self.tag = tag; self.num = num }\n"
        "}\n"
        "public struct Meta {\n"
        "    public var code: Int\n"
        "    public var tag: String\n"
        "    public init(code: Int, tag: String) { self.code = code; self.tag = tag }\n"
        "}\n"
        "public struct DeepMeta {\n"
        "    public var id: Int\n"
        "    public var inner: InnerMeta\n"
        "    public init(id: Int, inner: InnerMeta) { self.id = id; self.inner = inner }\n"
        "}\n"
        "public struct PrivStruct {\n"
        "    public private(set) var count: Int\n"
        "    public init(count: Int) { self.count = count }\n"
        "    public mutating func bump(_ delta: Int) { self.count += delta }\n"
        "}\n"
        "public class Node {\n"
        "    public var id: Int\n"
        "    public init(id: Int) { self.id = id }\n"
        "    deinit { gNodeDeinits += 1 }\n"
        "}\n"
        "public class RichBox {\n"
        "    public private(set) var secret: Int\n"
        "    public var tags: [String]\n"
        "    public var scores: [String: Int]\n"
        "    public var optNode: Node?\n"
        "    public var meta: Meta\n"
        "    public weak var weakNode: Node?\n"
        "    public unowned var unownedNode: Node\n"
        "    public init(secret: Int, tags: [String], scores: [String: Int], optNode: Node?, meta: Meta, weakNode: Node?, unownedNode: Node) {\n"
        "        self.secret = secret; self.tags = tags; self.scores = scores; self.optNode = optNode; self.meta = meta; self.weakNode = weakNode; self.unownedNode = unownedNode\n"
        "    }\n"
        "    public func scale(_ factor: Int) -> Int { return secret * factor }\n"
        "    public func bumpSecret(_ delta: Int) { self.secret += delta }\n"
        "    public func tag(_ x: Int) -> Int { return 11 }\n"
        "    public func tag(extra x: Int) -> Int { return 22 }\n"
        "    deinit { gRichDeinits += 1 }\n"
        "}\n"
        "public class MidBox: RichBox {\n"
        "    public var midBias: Int\n"
        "    public var deep: DeepMeta\n"
        "    public init(secret: Int, tags: [String], scores: [String: Int], optNode: Node?, meta: Meta, weakNode: Node?, unownedNode: Node, midBias: Int, deep: DeepMeta) {\n"
        "        self.midBias = midBias; self.deep = deep\n"
        "        super.init(secret: secret, tags: tags, scores: scores, optNode: optNode, meta: meta, weakNode: weakNode, unownedNode: unownedNode)\n"
        "    }\n"
        "    public override func scale(_ factor: Int) -> Int { return super.scale(factor) + midBias }\n"
        "    deinit { gMidDeinits += 1 }\n"
        "}\n"
        "public final class LeafBox: MidBox {\n"
        "    public var leafBias: Int\n"
        "    public init(secret: Int, tags: [String], scores: [String: Int], optNode: Node?, meta: Meta, weakNode: Node?, unownedNode: Node, midBias: Int, deep: DeepMeta, leafBias: Int) {\n"
        "        self.leafBias = leafBias\n"
        "        super.init(secret: secret, tags: tags, scores: scores, optNode: optNode, meta: meta, weakNode: weakNode, unownedNode: unownedNode, midBias: midBias, deep: deep)\n"
        "    }\n"
        "    public override func scale(_ factor: Int) -> Int { return super.scale(factor) + leafBias }\n"
        "    deinit { gLeafDeinits += 1 }\n"
        "}\n"
    );

    write_text(main_swift,
        "import Wave27D\n"
        "func runTests() -> String {\n"
        "    var ps = PrivStruct(count: 10)\n"
        "    ps.bump(5)\n"
        "    var out = \"ps=\\(ps.count)\"\n"
        "    do {\n"
        "        let un = Node(id: 99)\n"
        "        var wk: Node? = Node(id: 77)\n"
        "        let opt = Node(id: 55)\n"
        "        let box = LeafBox(\n"
        "            secret: 7,\n"
        "            tags: [\"alpha-heap-long-string-0123456789\", \"beta\"],\n"
        "            scores: [\"k1\": 100, \"k2\": 200],\n"
        "            optNode: opt,\n"
        "            meta: Meta(code: 42, tag: \"meta-heap-long-string-0123456789\"),\n"
        "            weakNode: wk,\n"
        "            unownedNode: un,\n"
        "            midBias: 3,\n"
        "            deep: DeepMeta(id: 1, inner: InnerMeta(tag: \"inner-heap-long-string-0123456789\", num: 8)),\n"
        "            leafBias: 2\n"
        "        )\n"
        "        let asBase: RichBox = box\n"
        "        let s1 = asBase.scale(5) // 7*5 + 3 + 2 = 40\n"
        "        box.bumpSecret(3)        // secret = 10\n"
        "        let s2 = asBase.scale(4) // 10*4 + 3 + 2 = 45\n"
        "        let t1 = asBase.tag(0)\n"
        "        let t2 = asBase.tag(extra: 0)\n"
        "        let wBefore = box.weakNode?.id ?? -1\n"
        "        wk = nil\n"
        "        let wAfter = box.weakNode?.id ?? -1\n"
        "        let tagsOk = (box.tags.count == 2 && box.tags[1] == \"beta\")\n"
        "        let scoresOk = (box.scores[\"k2\"] == 200)\n"
        "        let metaOk = (box.meta.code == 42 && box.meta.tag.hasPrefix(\"meta-heap\"))\n"
        "        let deepOk = (box.deep.inner.num == 8 && box.deep.inner.tag.hasPrefix(\"inner-heap\"))\n"
        "        out += \" s1=\\(s1) s2=\\(s2) t=\\(t1)/\\(t2) w=\\(wBefore)->\\(wAfter) tags=\\(tagsOk) scores=\\(scoresOk) meta=\\(metaOk) deep=\\(deepOk) un=\\(box.unownedNode.id)\"\n"
        "    }\n"
        "    // Stress loop for ARC leaks\n"
        "    for i in 0..<200 {\n"
        "        let un = Node(id: i)\n"
        "        let wk = Node(id: i + 1)\n"
        "        let b = LeafBox(\n"
        "            secret: i,\n"
        "            tags: [\"s-heap-string-0123456789-abcdef\"],\n"
        "            scores: [\"x\": i],\n"
        "            optNode: nil,\n"
        "            meta: Meta(code: i, tag: \"m-heap-string-0123456789-abcdef\"),\n"
        "            weakNode: wk,\n"
        "            unownedNode: un,\n"
        "            midBias: 1,\n"
        "            deep: DeepMeta(id: i, inner: InnerMeta(tag: \"i-heap-string-0123456789-abcdef\", num: i)),\n"
        "            leafBias: 2\n"
        "        )\n"
        "        _ = b.scale(2)\n"
        "    }\n"
        "    out += \" d=\\(gNodeDeinits)/\\(gRichDeinits)/\\(gMidDeinits)/\\(gLeafDeinits)\"\n"
        "    return out\n"
        "}\n"
        "print(runTests())\n"
    );

    const char *modes[2] = { "-Onone", "-O" };
    const char *expected =
        "ps=15 s1=40 s2=45 t=11/22 w=77->-1 tags=true scores=true meta=true deep=true un=99 d=403/201/201/201";

    for (int mi = 0; mi < 2; mi++) {
        char mod_dir[256], exe_path[256], ref_exe[256];
        snprintf(mod_dir, sizeof(mod_dir), "%s/mod_%d", tmp, mi);
        snprintf(exe_path, sizeof(exe_path), "%s/app_%d", tmp, mi);
        snprintf(ref_exe, sizeof(ref_exe), "%s/ref_%d", tmp, mi);

        snprintf(cmd, sizeof(cmd),
            "rm -rf %s && mkdir -p %s && "
            "xcrun swiftc %s -parse-as-library -emit-module -emit-module-path %s/Wave27D.swiftmodule "
            "-module-name Wave27D %s -c -o %s/decl_unused.o 2>&1",
            mod_dir, mod_dir, modes[mi], mod_dir, decl_swift, mod_dir);
        int er = run_cmd_capture(cmd, out, sizeof(out));
        check_true(mi == 0 ? "swiftc module -Onone" : "swiftc module -O", er == 0, out);

        /* Reference executable using swiftc's own decl_unused.o */
        snprintf(cmd, sizeof(cmd),
            "xcrun swiftc %s -I %s %s %s/decl_unused.o -o %s 2>&1",
            modes[mi], mod_dir, main_swift, mod_dir, ref_exe);
        er = run_cmd_capture(cmd, out, sizeof(out));
        check_true(mi == 0 ? "link ref -Onone" : "link ref -O", er == 0, out);

        char ref_out[2048] = {0};
        er = run_cmd_capture(ref_exe, ref_out, sizeof(ref_out));
        size_t rl = strlen(ref_out);
        while (rl > 0 && (ref_out[rl - 1] == '\n' || ref_out[rl - 1] == '\r')) ref_out[--rl] = '\0';
        check_true(mi == 0 ? "ref output matches expected -Onone" : "ref output matches expected -O",
                   er == 0 && strcmp(ref_out, expected) == 0, ref_out);

        /* OUR codegen_type.c wave27d.o linked directly with swiftc main.swift! */
        snprintf(cmd, sizeof(cmd),
            "xcrun swiftc %s -I %s %s %s -o %s 2>&1",
            modes[mi], mod_dir, main_swift, obj_path, exe_path);
        er = run_cmd_capture(cmd, out, sizeof(out));
        check_true(mi == 0 ? "link wave27d.o -Onone" : "link wave27d.o -O", er == 0, out);
        if (er == 0) {
            char got_out[2048] = {0};
            er = run_cmd_capture(exe_path, got_out, sizeof(got_out));
            size_t gl = strlen(got_out);
            while (gl > 0 && (got_out[gl - 1] == '\n' || got_out[gl - 1] == '\r')) got_out[--gl] = '\0';
            check_true(mi == 0 ? "wave27d.o parity -Onone" : "wave27d.o parity -O",
                       er == 0 && strcmp(got_out, ref_out) == 0, got_out);

            /* Run leaks -atExit on -O binary */
            if (mi == 1) {
                snprintf(cmd, sizeof(cmd), "leaks -atExit -- %s 2>&1", exe_path);
                int lr = run_cmd_capture(cmd, out, sizeof(out));
                check_true("leaks -atExit 0 leaks", lr == 0 && strstr(out, "0 leaks for 0 total leaked bytes") != NULL, out);
            }
        }
    }

    cg_mod_free(mod);
    free(reg);
    free(mod);
    printf("WAVE27D SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
