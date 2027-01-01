/*
 * test_wave23e.c — End-to-end verification for Wave-23E (codegen_type.{h,c}):
 *   1. weak & unowned Swift class reference fields in structs & classes
 *      (weak zeroing on dealloc, unowned read/assign, VWT wCP/wxx/wcp/wca/wtk/wta,
 *       Optional<UnownedBox> wet/wst extra inhabitant, Holder class deinit).
 *   2. @propertyWrapper helpers (_prop backing storage, prop vg/vs/vM, $prop vg,
 *      vpfP/vpfF backing init helpers) on both struct and class owners.
 *   3. KeyPath descriptors & runtime emission (\T.field) — struct read-only &
 *      writable KeyPath, class read-only & writable Int/String KeyPath, verified
 *      both through emitted helpers and directly via Swift 6.4.4 `obj[keyPath: kp]`.
 *   4. Verified against real swiftc 6.4.4 + `leaks -atExit` (0 leaks, 0 bytes).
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

/* Custom body callback: Clamped.projectedValue.vg -> (self.storage > 0) */
static void emit_clamped_projected_gt_zero(CgModule *mod, const void *owner_desc, void *user_ctx) {
    (void)owner_desc;
    (void)user_ctx;
    MeBuilder *m = &mod->me;
    int tx = mod->secs.text;
    /* Direct struct Clamped (1 Int field at x0): cmp x0, #0; cset w0, gt (csinc w0,wzr,wzr,le); ret */
    me_emit_u32(m, tx, 0xF100001Fu); /* cmp x0, #0 */
    me_emit_u32(m, tx, 0x1A9FD7E0u); /* csinc w0, wzr, wzr, le -> cset w0, gt */
    me_emit_u32(m, tx, 0xD65F03C0u); /* ret */
}

/* Custom body callback: Clamped.wrappedValue setter -> self.storage = newValue (x0 -> [x20]) */
static void emit_clamped_wrapped_set(CgModule *mod, const void *owner_desc, void *user_ctx) {
    (void)owner_desc;
    (void)user_ctx;
    MeBuilder *m = &mod->me;
    int tx = mod->secs.text;
    me_emit_u32(m, tx, me_str_x_imm(0, 20, 0));
    me_emit_u32(m, tx, 0xD65F03C0u); /* ret */
}

/* Emit Clamped.init(wrappedValue: Int) -> Clamped (returns x0 directly) */
static void emit_clamped_init(CgModule *mod, const char *mod_name) {
    char sym[CG_SYM_CAP];
    CgtParam p = { "wrappedValue", "wrappedValue", cgt_ty_int() };
    cgt_mangle_member_sym(sym, sizeof(sym), mod_name, "Clamped", 'V', "", &p, 1, cgt_ty_void(), "cfC");
    cg_emit_align_text(mod);
    me_def_here(&mod->me, sym, mod->secs.text, true, false, false);
    me_emit_u32(&mod->me, mod->secs.text, 0xD65F03C0u); /* ret */
}

/* Emit Settings.init(count: Int) -> Settings (calls Clamped.init(wrappedValue:)) */
static void emit_settings_init(CgModule *mod, const char *mod_name) {
    char sym[CG_SYM_CAP], wrap_init[CG_SYM_CAP];
    CgtParam p1 = { "count", "count", cgt_ty_int() };
    CgtParam p2 = { "wrappedValue", "wrappedValue", cgt_ty_int() };
    cgt_mangle_member_sym(sym, sizeof(sym), mod_name, "Settings", 'V', "", &p1, 1, cgt_ty_void(), "cfC");
    cgt_mangle_member_sym(wrap_init, sizeof(wrap_init), mod_name, "Clamped", 'V', "", &p2, 1, cgt_ty_void(), "cfC");
    cg_emit_align_text(mod);
    me_def_here(&mod->me, sym, mod->secs.text, true, false, false);
    me_emit_u32(&mod->me, mod->secs.text, 0xA9BF7BFDu); /* stp x29, x30, [sp, #-16]! */
    me_emit_u32(&mod->me, mod->secs.text, 0x910003FDu); /* mov x29, sp */
    me_emit_bl(&mod->me, mod->secs.text, wrap_init);
    me_emit_u32(&mod->me, mod->secs.text, 0xA8C17BFDu); /* ldp x29, x30, [sp], #16 */
    me_emit_u32(&mod->me, mod->secs.text, 0xD65F03C0u); /* ret */
}

/* Check exact Swift 6.4.4 mangling parity */
static void test_mangling(void) {
    char buf[CG_SYM_CAP];
    CgtRegistry *reg = calloc(1, sizeof(*reg));
    CgModule *mod = calloc(1, sizeof(*mod));
    assert(reg && mod);
    cg_mod_init(mod, "W23E");
    cgt_init(reg, mod);

    CgtClassDesc tgt = {0};
    tgt.name = "Target";
    tgt.is_public = true;
    int ti = cgt_add_class(reg, &tgt);

    cgt_mangle_member_sym(buf, sizeof(buf), "W23E", "WeakBox", 'V', "ref", NULL, 0, cgt_ty_weak_class(reg, ti), "vg");
    check_true("mangle_weak_vg", strcmp(buf, "_$s4W23E7WeakBoxV3refAA6TargetCSgvg") == 0, buf);

    cgt_mangle_member_sym(buf, sizeof(buf), "W23E", "UnownedBox", 'V', "ref", NULL, 0, cgt_ty_unowned_class(reg, ti), "vg");
    check_true("mangle_unowned_vg", strcmp(buf, "_$s4W23E10UnownedBoxV3refAA6TargetCvg") == 0, buf);

    cgt_mangle_member_sym(buf, sizeof(buf), "W23E", "Settings", 'V', "$count", NULL, 0, cgt_ty_bool(), "vg");
    check_true("mangle_wrapper_projected", strcmp(buf, "_$s4W23E8SettingsV6$countSbvg") == 0, buf);

    cgt_mangle_member_sym(buf, sizeof(buf), "W23E", "Settings", 'V', "count", NULL, 0, cgt_ty_int(), "vpfP");
    check_true("mangle_wrapper_vpfP", strcmp(buf, "_$s4W23E8SettingsV5countSivpfP") == 0, buf);

    cg_mod_free(mod);
    free(mod);
    free(reg);
}

static bool emit_wave23e_module(const char *obj_path) {
    CgModule *modp = calloc(1, sizeof(*modp));
    CgtRegistry *regp = calloc(1, sizeof(*regp));
    assert(modp && regp);
    CgModule *mod = modp;
    CgtRegistry *reg = regp;
    cg_mod_init(mod, "Wave23E");
    cgt_init(reg, mod);

    /* public var deinitCount: Int = 0 */
    cgt_emit_global_int(reg, "deinitCount", true);

    /* public class Target { let tag: Int; var value: Int; var name: String; init(tag:value:name:); deinit { deinitCount += 1 } } */
    CgtClassDesc target = {0};
    target.name = "Target";
    target.is_public = true;
    target.is_final = false;
    target.nfields = 3;
    target.fields[0] = (CgtField){ "tag",   cgt_ty_int(),    0, false, false, false, 0 };
    target.fields[1] = (CgtField){ "value", cgt_ty_int(),    0, true,  false, false, 1 };
    target.fields[2] = (CgtField){ "name",  cgt_ty_string(), 0, true,  false, false, 2 };
    target.ninit_params = 3;
    target.init_field_indices[0] = 0;
    target.init_field_indices[1] = 1;
    target.init_field_indices[2] = 2;
    target.deinit_inc_global = "deinitCount";
    int target_idx = cgt_add_class(reg, &target);

    /* public struct WeakBox { public weak var ref: Target? } */
    CgtStructDesc weakbox = {0};
    weakbox.name = "WeakBox";
    weakbox.is_public = true;
    weakbox.nfields = 1;
    weakbox.fields[0] = (CgtField){ "ref", cgt_ty_weak_class(reg, target_idx), 0, true, true, false, 0 };
    int weakbox_idx = cgt_add_struct(reg, &weakbox);

    /* public struct UnownedBox { public unowned var ref: Target } */
    CgtStructDesc unownedbox = {0};
    unownedbox.name = "UnownedBox";
    unownedbox.is_public = true;
    unownedbox.nfields = 1;
    unownedbox.fields[0] = (CgtField){ "ref", cgt_ty_unowned_class(reg, target_idx), 0, true, false, false, 0 };
    int unownedbox_idx = cgt_add_struct(reg, &unownedbox);

    /* public class Holder { public weak var wref: Target?; public unowned var uref: Target } */
    CgtClassDesc holder = {0};
    holder.name = "Holder";
    holder.is_public = true;
    holder.is_final = false;
    holder.nfields = 2;
    holder.fields[0] = (CgtField){ "wref", cgt_ty_weak_class(reg, target_idx),    0, true, true,  false, 0 };
    holder.fields[1] = (CgtField){ "uref", cgt_ty_unowned_class(reg, target_idx), 0, true, false, false, 1 };
    holder.ninit_params = 2;
    holder.init_field_indices[0] = 0;
    holder.init_field_indices[1] = 1;
    int holder_idx = cgt_add_class(reg, &holder);

    /* @propertyWrapper public struct Clamped { var storage: Int; wrappedValue: Int; projectedValue: Bool; init(wrappedValue:) } */
    CgtStructDesc clamped = {0};
    clamped.name = "Clamped";
    clamped.is_public = true;
    clamped.nfields = 1;
    clamped.fields[0] = (CgtField){ "storage", cgt_ty_int(), 0, true, false, false, 0 };
    clamped.nprops = 2;
    clamped.props[0] = (CgtComputedPropDesc){
        .name = "wrappedValue",
        .type = cgt_ty_int(),
        .is_public = true,
        .body_kind = CGT_BODY_RETURN_SELF_FIELD,
        .field_name = "storage",
    };
    clamped.props[1] = (CgtComputedPropDesc){
        .name = "projectedValue",
        .type = cgt_ty_bool(),
        .is_public = true,
        .body_kind = CGT_BODY_CUSTOM_CB,
        .custom_cb = emit_clamped_projected_gt_zero,
    };
    int clamped_idx = cgt_add_struct(reg, &clamped);

    /* public struct Settings { @Clamped public var count: Int } */
    CgtStructDesc settings = {0};
    settings.name = "Settings";
    settings.is_public = true;
    settings.nfields = 1;
    settings.fields[0] = (CgtField){ "_count", cgt_ty_struct(reg, clamped_idx), 0, true, false, false, 0 };
    int settings_idx = cgt_add_struct(reg, &settings);

    /* public class Profile { @Clamped public var score: Int; init(_score: Clamped) } */
    CgtClassDesc profile = {0};
    profile.name = "Profile";
    profile.is_public = true;
    profile.is_final = true;
    profile.nfields = 1;
    profile.fields[0] = (CgtField){ "_score", cgt_ty_struct(reg, clamped_idx), 0, true, false, false, 0 };
    profile.ninit_params = 0;
    int profile_idx = cgt_add_class(reg, &profile);

    /* public struct Pair { public let id: Int; public var score: Int } */
    CgtStructDesc pair = {0};
    pair.name = "Pair";
    pair.is_public = true;
    pair.nfields = 2;
    pair.fields[0] = (CgtField){ "id",    cgt_ty_int(), 0, false, false, false, 0 };
    pair.fields[1] = (CgtField){ "score", cgt_ty_int(), 0, true,  false, false, 1 };
    int pair_idx = cgt_add_struct(reg, &pair);

    bool ok = true;
    ok = ok && cgt_emit_class(reg, target_idx);
    ok = ok && cgt_emit_struct(reg, weakbox_idx);
    ok = ok && cgt_emit_struct(reg, unownedbox_idx);
    ok = ok && cgt_emit_class(reg, holder_idx);
    ok = ok && cgt_emit_struct(reg, clamped_idx);

    /* Emit Clamped.wrappedValue.vs + Clamped.init(wrappedValue:) + Settings.init(count:) */
    {
        char sym[CG_SYM_CAP];
        cgt_mangle_member_sym(sym, sizeof(sym), "Wave23E", "Clamped", 'V', "wrappedValue", NULL, 0, cgt_ty_int(), "vs");
        cg_emit_align_text(mod);
        me_def_here(&mod->me, sym, mod->secs.text, true, false, false);
        emit_clamped_wrapped_set(mod, NULL, NULL);
        emit_clamped_init(mod, "Wave23E");
        emit_settings_init(mod, "Wave23E");
    }

    ok = ok && cgt_emit_struct(reg, settings_idx);
    ok = ok && cgt_emit_class(reg, profile_idx);
    ok = ok && cgt_emit_struct(reg, pair_idx);

    /* Emit @propertyWrapper helpers for Settings.count & Profile.score */
    CgtPropertyWrapperDesc pw_struct = {
        .prop_name = "count",
        .wrapped_ty = cgt_ty_int(),
        .wrapper_struct_idx = clamped_idx,
        .wrapper_class_idx = -1,
        .is_public = true,
        .is_writable = true,
        .has_projected_value = true,
        .projected_ty = cgt_ty_bool(),
        .emit_init_helpers = true,
    };
    ok = ok && cgt_emit_struct_property_wrapper(reg, settings_idx, &pw_struct);

    CgtPropertyWrapperDesc pw_class = {
        .prop_name = "score",
        .backing_field_name = "_score",
        .wrapped_ty = cgt_ty_int(),
        .wrapper_struct_idx = clamped_idx,
        .wrapper_class_idx = -1,
        .is_public = true,
        .is_writable = true,
        .has_projected_value = true,
        .projected_ty = cgt_ty_bool(),
        .emit_init_helpers = false,
    };
    ok = ok && cgt_emit_class_property_wrapper(reg, profile_idx, &pw_class);

    /* Emit KeyPath getters & read/write helpers */
    CgtKeyPathDesc kp_pair_id    = { "Pair",   false, "id",    false, NULL };
    CgtKeyPathDesc kp_pair_score = { "Pair",   false, "score", true,  NULL };
    CgtKeyPathDesc kp_tgt_tag    = { "Target", true,  "tag",   false, NULL };
    CgtKeyPathDesc kp_tgt_value  = { "Target", true,  "value", true,  NULL };
    CgtKeyPathDesc kp_tgt_name   = { "Target", true,  "name",  true,  NULL };

    ok = ok && cgt_emit_get_keypath_fn(reg, "_w23e_kp_pair_id",    &kp_pair_id,    true);
    ok = ok && cgt_emit_get_keypath_fn(reg, "_w23e_kp_pair_score", &kp_pair_score, true);
    ok = ok && cgt_emit_get_keypath_fn(reg, "_w23e_kp_tgt_tag",    &kp_tgt_tag,    true);
    ok = ok && cgt_emit_get_keypath_fn(reg, "_w23e_kp_tgt_value",  &kp_tgt_value,  true);
    ok = ok && cgt_emit_get_keypath_fn(reg, "_w23e_kp_tgt_name",   &kp_tgt_name,   true);

    ok = ok && cgt_emit_keypath_read_fn(reg,  "_w23e_read_pair_id",     &kp_pair_id,    true);
    ok = ok && cgt_emit_keypath_write_fn(reg, "_w23e_write_pair_score", &kp_pair_score, true);
    ok = ok && cgt_emit_keypath_read_fn(reg,  "_w23e_read_tgt_value",   &kp_tgt_value,  true);
    ok = ok && cgt_emit_keypath_write_fn(reg, "_w23e_write_tgt_value",  &kp_tgt_value,  true);

    /* Sanity check weak/unowned layout invariants */
    check_true("layout_weakbox_noninline",
               reg->structs[weakbox_idx].has_weak_fields &&
               reg->structs[weakbox_idx].is_noninline &&
               reg->structs[weakbox_idx].xi_count == 0,
               "WeakBox must be noninline with xi_count=0");
    check_true("layout_unownedbox_xi1",
               reg->structs[unownedbox_idx].has_unowned_fields &&
               !reg->structs[unownedbox_idx].is_noninline &&
               reg->structs[unownedbox_idx].xi_count == 1,
               "UnownedBox must be inline with xi_count=1");

    if (ok) ok = cg_mod_write_obj(mod, obj_path, CG_PLAT_MACOS);
    cg_mod_free(mod);
    free(modp);
    free(regp);
    return ok;
}

static void test_live_swiftc_and_leaks(void) {
    char dir[256], lib_sw[320], main_sw[320], lib_o[320], main_o[320], map_json[320], bin[320];
    char cmd[2048], out[8192];
    int pid = (int)getpid();
    snprintf(dir, sizeof(dir), "/tmp/w23e_live_%d", pid);
    snprintf(lib_sw, sizeof(lib_sw), "%s/Lib.swift", dir);
    snprintf(main_sw, sizeof(main_sw), "%s/main.swift", dir);
    snprintf(lib_o, sizeof(lib_o), "%s/Lib.o", dir);
    snprintf(main_o, sizeof(main_o), "%s/main.o", dir);
    snprintf(map_json, sizeof(map_json), "%s/map.json", dir);
    snprintf(bin, sizeof(bin), "%s/runner", dir);
    snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s", dir, dir);
    assert(system(cmd) == 0);

    bool emitted = emit_wave23e_module(lib_o);
    check_true("emit_wave23e_obj", emitted, "emit_wave23e_module failed");
    if (!emitted) return;

    write_text(lib_sw,
        "public var deinitCount: Int = 0\n"
        "public class Target {\n"
        "    public let tag: Int\n"
        "    public var value: Int\n"
        "    public var name: String\n"
        "    public init(tag: Int, value: Int, name: String) {\n"
        "        self.tag = tag; self.value = value; self.name = name\n"
        "    }\n"
        "    deinit { deinitCount += 1 }\n"
        "}\n"
        "public struct WeakBox {\n"
        "    public weak var ref: Target?\n"
        "    public init(ref: Target?) { self.ref = ref }\n"
        "}\n"
        "public struct UnownedBox {\n"
        "    public unowned var ref: Target\n"
        "    public init(ref: Target) { self.ref = ref }\n"
        "}\n"
        "public class Holder {\n"
        "    public weak var wref: Target?\n"
        "    public unowned var uref: Target\n"
        "    public init(wref: Target?, uref: Target) {\n"
        "        self.wref = wref; self.uref = uref\n"
        "    }\n"
        "}\n"
        "@propertyWrapper\n"
        "public struct Clamped {\n"
        "    public var storage: Int\n"
        "    public var wrappedValue: Int {\n"
        "        get { storage }\n"
        "        set { storage = newValue }\n"
        "    }\n"
        "    public var projectedValue: Bool { storage > 0 }\n"
        "    public init(wrappedValue: Int) { self.storage = wrappedValue }\n"
        "}\n"
        "public struct Settings {\n"
        "    @Clamped public var count: Int\n"
        "    public init(count: Int) { self._count = Clamped(wrappedValue: count) }\n"
        "}\n"
        "public final class Profile {\n"
        "    @Clamped public var score: Int\n"
        "    public init() { self._score = Clamped(wrappedValue: 0) }\n"
        "}\n"
        "public struct Pair {\n"
        "    public let id: Int\n"
        "    public var score: Int\n"
        "    public init(id: Int, score: Int) { self.id = id; self.score = score }\n"
        "}\n"
    );

    write_text(main_sw,
        "@_silgen_name(\"w23e_kp_pair_id\") func kpPairId() -> KeyPath<Pair, Int>\n"
        "@_silgen_name(\"w23e_kp_pair_score\") func kpPairScore() -> WritableKeyPath<Pair, Int>\n"
        "@_silgen_name(\"w23e_kp_tgt_tag\") func kpTgtTag() -> KeyPath<Target, Int>\n"
        "@_silgen_name(\"w23e_kp_tgt_value\") func kpTgtValue() -> ReferenceWritableKeyPath<Target, Int>\n"
        "@_silgen_name(\"w23e_kp_tgt_name\") func kpTgtName() -> ReferenceWritableKeyPath<Target, String>\n"
        "@_silgen_name(\"w23e_read_pair_id\") func readPairId(_ p: Pair) -> Int\n"
        "@_silgen_name(\"w23e_write_pair_score\") func writePairScore(_ p: inout Pair, _ v: Int)\n"
        "@_silgen_name(\"w23e_read_tgt_value\") func readTgtVal(_ t: Target) -> Int\n"
        "@_silgen_name(\"w23e_write_tgt_value\") func writeTgtVal(_ t: Target, _ v: Int)\n"
        "@inline(never) func testWeakAndUnowned() {\n"
        "    var wb = WeakBox(ref: nil)\n"
        "    var h: Holder? = nil\n"
        "    do {\n"
        "        let t1 = Target(tag: 1, value: 42, name: \"alpha\")\n"
        "        let t2 = Target(tag: 2, value: 99, name: \"beta\")\n"
        "        wb = WeakBox(ref: t1)\n"
        "        var wbCopy = wb\n"
        "        var boxed: Any = wbCopy\n"
        "        let unboxed = boxed as! WeakBox\n"
        "        print(\"wb_live:\\(wb.ref?.value ?? -1):\\(wbCopy.ref?.value ?? -1):\\(unboxed.ref?.value ?? -1)\")\n"
        "        wbCopy.ref = t2\n"
        "        print(\"wb_copy:\\(wbCopy.ref?.value ?? -1)\")\n"
        "        boxed = 0\n"
        "        wbCopy = wb\n"
        "        let ub = UnownedBox(ref: t1)\n"
        "        let optUb: UnownedBox? = ub\n"
        "        let nilUb: UnownedBox? = nil\n"
        "        var ub2 = UnownedBox(ref: t2)\n"
        "        ub2 = ub\n"
        "        print(\"ub:\\(ub.ref.value):\\(optUb?.ref.value ?? -1):\\(nilUb == nil):\\(ub2.ref.value)\")\n"
        "        h = Holder(wref: t1, uref: t2)\n"
        "        print(\"holder_live:\\(h?.wref?.value ?? -1):\\(h?.uref.value ?? -1)\")\n"
        "        // Keep t2 alive for unowned ref while t1 drops\n"
        "        _ = ub2\n"
        "        h = nil\n"
        "    }\n"
        "    print(\"wb_dead:\\(wb.ref == nil):deinit=\\(deinitCount)\")\n"
        "}\n"
        "@inline(never) func testWeakZeroWithSurvivor() {\n"
        "    let survivor = Target(tag: 10, value: 100, name: \"stay\")\n"
        "    let h = Holder(wref: nil, uref: survivor)\n"
        "    var wb = WeakBox(ref: nil)\n"
        "    do {\n"
        "        let temp = Target(tag: 11, value: 111, name: \"gone\")\n"
        "        wb = WeakBox(ref: temp)\n"
        "        h.wref = temp\n"
        "        print(\"h_live:\\(h.wref?.value ?? -1):\\(wb.ref?.value ?? -1)\")\n"
        "    }\n"
        "    print(\"h_dead:\\(h.wref == nil):\\(wb.ref == nil):\\(h.uref.value):deinit=\\(deinitCount)\")\n"
        "}\n"
        "@inline(never) func testPropertyWrappers() {\n"
        "    var s = Settings(count: 7)\n"
        "    let p1 = s.$count\n"
        "    let v1 = s.count\n"
        "    s.count += 5\n"
        "    let v2 = s.count\n"
        "    s.count = -3\n"
        "    print(\"pw_struct:\\(v1):\\(p1):\\(v2):\\(s.count):\\(s.$count)\")\n"
        "    let prof = Profile()\n"
        "    prof.score = 12\n"
        "    let sp1 = prof.$score\n"
        "    prof.score += 8\n"
        "    let sv1 = prof.score\n"
        "    prof.score = 0\n"
        "    print(\"pw_class:\\(sv1):\\(sp1):\\(prof.score):\\(prof.$score)\")\n"
        "}\n"
        "@inline(never) func testKeyPaths() {\n"
        "    var p = Pair(id: 11, score: 22)\n"
        "    let kId = kpPairId()\n"
        "    let kScore = kpPairScore()\n"
        "    let id1 = p[keyPath: kId]\n"
        "    let id2 = readPairId(p)\n"
        "    p[keyPath: kScore] = 55\n"
        "    let sc1 = p[keyPath: kScore]\n"
        "    writePairScore(&p, 88)\n"
        "    print(\"kp_struct:\\(id1):\\(id2):\\(sc1):\\(p.score)\")\n"
        "    let t = Target(tag: 3, value: 10, name: \"hello\")\n"
        "    let kTag = kpTgtTag()\n"
        "    let kVal = kpTgtValue()\n"
        "    let kName = kpTgtName()\n"
        "    let tv1 = t[keyPath: kVal]\n"
        "    t[keyPath: kVal] = 777\n"
        "    let tv2 = readTgtVal(t)\n"
        "    writeTgtVal(t, 999)\n"
        "    t[keyPath: kName] = \"updated\"\n"
        "    print(\"kp_class:\\(t[keyPath: kTag]):\\(tv1):\\(tv2):\\(t.value):\\(t[keyPath: kName])\")\n"
        "}\n"
        "@main enum App {\n"
        "    static func main() {\n"
        "        testWeakAndUnowned()\n"
        "        testWeakZeroWithSurvivor()\n"
        "        testPropertyWrappers()\n"
        "        testKeyPaths()\n"
        "        print(\"final_deinit=\\(deinitCount)\")\n"
        "    }\n"
        "}\n"
    );

    char map_body[1024];
    snprintf(map_body, sizeof(map_body),
        "{\"%s\":{\"object\":\"%s\"},\"%s\":{\"object\":\"%s/ignL.o\"}}\n",
        main_sw, main_o, lib_sw, dir);
    write_text(map_json, map_body);

    snprintf(cmd, sizeof(cmd),
        "xcrun swiftc -parse-as-library -module-name Wave23E -c -Onone -output-file-map %s %s %s 2>&1 && "
        "xcrun swiftc %s %s -o %s 2>&1 && timeout 5 %s 2>&1",
        map_json, main_sw, lib_sw, lib_o, main_o, bin, bin);
    int rc = run_cmd_capture(cmd, out, sizeof(out));
    const char *expected =
        "wb_live:42:42:42\n"
        "wb_copy:99\n"
        "ub:42:42:true:42\n"
        "holder_live:42:99\n"
        "wb_dead:true:deinit=2\n"
        "h_live:111:111\n"
        "h_dead:true:true:100:deinit=3\n"
        "pw_struct:7:true:12:-3:false\n"
        "pw_class:20:true:0:false\n"
        "kp_struct:11:11:55:88\n"
        "kp_class:3:10:777:999:updated\n"
        "final_deinit=5\n";
    if (rc != 0 || strcmp(out, expected) != 0) {
        printf("[FAIL] live_swiftc_run (rc=%d)\n--- expected ---\n%s--- got ---\n%s\n", rc, expected, out);
        g_fail++;
    } else {
        check_true("live_swiftc_run", true, NULL);
    }

    /* Memory leak check via leaks -atExit */
    if (rc == 0) {
        char lk_out[8192];
        snprintf(cmd, sizeof(cmd), "timeout 5 leaks -atExit -- %s 2>&1", bin);
        int lrc = run_cmd_capture(cmd, lk_out, sizeof(lk_out));
        bool zero_leaks = (strstr(lk_out, "0 leaks for 0 total leaked bytes") != NULL);
        check_true("leaks_zero_bytes", lrc == 0 && zero_leaks, lk_out);
    }

    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    (void)system(cmd);
}

int main(void) {
    test_mangling();
    test_live_swiftc_and_leaks();
    printf("\n=== test_wave23e: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
