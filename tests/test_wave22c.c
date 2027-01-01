/*
 * test_wave22c.c — Verification for Wave-22C:
 *   1. Non-`final` class stored-property vtable slots (vg/vs/vM + vpWvd + vpMV + Tq)
 *      called from real swiftc 6.4.4 -O and -Onone callers (no SIGBUS, exact r/w, 0 leaks).
 *   2. Subclass inheritance & OverrideTable compat (Box -> SubBox) under -O and -Onone.
 *   3. `final` class stays lean (no vg/vs/vM vtable slots).
 *   4. Static constants & mutable statics (cg_fn_emit_static_const) on struct, enum, class
 *      including Int/UInt16/Int32/Bool/Double/CGFloat/String (small + long)/struct literal
 *      and lazy swift_once initialization (Wz/WZ/vau/vgZ/vsZ/vMZ) with single-init proof.
 *   5. Extension methods & computed getters (cg_fn_emit_ext_method / cg_fn_emit_ext_getter)
 *      on String and Int linked & executed by real swiftc 6.4.4 (-O and -Onone), plus
 *      Foundation.URL and __C.CGSize exact mangling verification.
 */
#include "../src/codegen_fn.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_pass = 0;
static int g_fail = 0;

static void check(bool cond, const char *name) {
    if (cond) {
        printf("[PASS] %s\n", name);
        g_pass++;
    } else {
        printf("[FAIL] %s\n", name);
        g_fail++;
    }
}

static void write_text(const char *path, const char *txt) {
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    size_t n = strlen(txt);
    assert(fwrite(txt, 1, n, f) == n);
    fclose(f);
}

static int run_cmd_capture(const char *cmd, char *out, size_t cap) {
    if (out && cap > 0) out[0] = '\0';
    FILE *p = popen(cmd, "r");
    if (!p) return -1;
    size_t pos = 0;
    if (out && cap > 1) {
        size_t n;
        while (pos + 1 < cap && (n = fread(out + pos, 1, cap - 1 - pos, p)) > 0) pos += n;
        out[pos] = '\0';
    } else {
        char buf[256];
        while (fread(buf, 1, sizeof(buf), p) > 0) {}
    }
    int st = pclose(p);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static bool check_leaks_zero(const char *bin, char *out, size_t cap) {
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "perl -e 'alarm 60; exec @ARGV' leaks -atExit -- %s 2>&1", bin);
    int rc = run_cmd_capture(cmd, out, cap);
    if (rc != 0) return false;
    return strstr(out, "0 leaks for 0 total leaked bytes") != NULL;
}

static bool run_swiftc_hybrid(const char *dir, const char *mod_name, const char *opt_flag,
                              const char *obj_path, const char *swift_if_src,
                              const char *caller_src, const char *expected_out,
                              const char *test_name, bool verify_leaks) {
    char lib_sw[320], call_sw[320], bin[320], cmd[1536], out[16384];
    snprintf(lib_sw, sizeof(lib_sw), "%s/%s.swift", dir, mod_name);
    snprintf(call_sw, sizeof(call_sw), "%s/main.swift", dir);
    snprintf(bin, sizeof(bin), "%s/runner_%s", dir, (strcmp(opt_flag, "-O") == 0) ? "O" : "Onone");
    write_text(lib_sw, swift_if_src);
    write_text(call_sw, caller_src);

    snprintf(cmd, sizeof(cmd),
             "xcrun swiftc %s -emit-module -emit-module-path %s/%s.swiftmodule -module-name %s -parse-as-library %s 2>&1",
             opt_flag, dir, mod_name, mod_name, lib_sw);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) {
        printf("[FAIL] %s (%s): emit-module failed:\n%s\n", test_name, opt_flag, out);
        g_fail++;
        return false;
    }

    snprintf(cmd, sizeof(cmd),
             "xcrun swiftc %s -I %s %s %s -o %s 2>&1",
             opt_flag, dir, call_sw, obj_path, bin);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) {
        printf("[FAIL] %s (%s): link failed:\n%s\n", test_name, opt_flag, out);
        g_fail++;
        return false;
    }

    snprintf(cmd, sizeof(cmd), "perl -e 'alarm 5; exec @ARGV' %s 2>&1", bin);
    int rc = run_cmd_capture(cmd, out, sizeof(out));
    if (rc != 0 || strcmp(out, expected_out) != 0) {
        printf("[FAIL] %s (%s): rc=%d expected=[%s] got=[%s]\n",
               test_name, opt_flag, rc, expected_out, out);
        g_fail++;
        return false;
    }

    if (verify_leaks) {
        if (!check_leaks_zero(bin, out, sizeof(out))) {
            printf("[FAIL] %s (%s): leaks check failed:\n%s\n", test_name, opt_flag, out);
            g_fail++;
            return false;
        }
    }
    printf("[PASS] %s (%s)%s\n", test_name, opt_flag, verify_leaks ? " [0 leaks]" : "");
    g_pass++;
    return true;
}

/* ---- AST builders ---- */
static CgExpr *ex_int(int64_t v) {
    CgExpr *e = calloc(1, sizeof(*e));
    e->kind = CG_EXPR_INT_LIT; e->type = cg_ty_int(); e->u.int_val = v; return e;
}
static CgExpr *ex_cgfloat(double v) {
    CgExpr *e = calloc(1, sizeof(*e));
    e->kind = CG_EXPR_DOUBLE_LIT; e->type = cg_ty_cgfloat(); e->u.double_val = v; return e;
}
static CgExpr *ex_str(const char *s) {
    CgExpr *e = calloc(1, sizeof(*e));
    e->kind = CG_EXPR_STRING_LIT; e->type = cg_ty_string();
    e->u.str_val.ptr = s; e->u.str_val.len = strlen(s); return e;
}
static CgExpr *ex_var(const char *name, CgType ty) {
    CgExpr *e = calloc(1, sizeof(*e));
    e->kind = CG_EXPR_VAR; e->type = ty; e->u.var_name = name; return e;
}
static CgExpr *ex_self(CgType ty) {
    CgExpr *e = calloc(1, sizeof(*e));
    e->kind = CG_EXPR_SELF; e->type = ty; return e;
}
static CgExpr *ex_cfield(CgExpr *base, const char *fname, CgType fty) {
    CgExpr *e = calloc(1, sizeof(*e));
    e->kind = CG_EXPR_CLASS_FIELD; e->type = fty;
    e->u.class_field.base = base; e->u.class_field.field_name = fname; return e;
}
static CgExpr *ex_bin(CgBinOp op, CgExpr *a, CgExpr *b, CgType ty) {
    CgExpr *e = calloc(1, sizeof(*e));
    e->kind = CG_EXPR_BINOP; e->type = ty;
    e->u.binop.op = op; e->u.binop.lhs = a; e->u.binop.rhs = b; return e;
}
static CgExpr *ex_strlen(CgExpr *s) {
    CgExpr *e = calloc(1, sizeof(*e));
    e->kind = CG_EXPR_STRING_COUNT; e->type = cg_ty_int(); e->u.str_operand = s; return e;
}
static CgExpr *ex_call0(const char *sym, CgType ret) {
    CgExpr *e = calloc(1, sizeof(*e));
    e->kind = CG_EXPR_CALL; e->type = ret;
    e->u.call.sym = sym; e->u.call.ret_ty = ret; e->u.call.nargs = 0; return e;
}
static CgExpr *ex_call1(const char *sym, CgExpr *a, CgType aty, CgType ret) {
    CgExpr *e = calloc(1, sizeof(*e));
    e->kind = CG_EXPR_CALL; e->type = ret;
    e->u.call.sym = sym; e->u.call.ret_ty = ret;
    e->u.call.args[0] = a; e->u.call.arg_tys[0] = aty; e->u.call.nargs = 1; return e;
}
static CgStmt *st_ret(CgExpr *e) {
    CgStmt *s = calloc(1, sizeof(*s));
    s->kind = CG_STMT_RETURN; s->u.ret_expr = e; return s;
}
static CgStmt *st_expr(CgExpr *e) {
    CgStmt *s = calloc(1, sizeof(*s));
    s->kind = CG_STMT_EXPR; s->u.expr = e; return s;
}
static CgStmt *st_block(CgStmt **arr, int n) {
    CgStmt *s = calloc(1, sizeof(*s));
    s->kind = CG_STMT_BLOCK; s->u.block.stmts = arr; s->u.block.count = n; return s;
}
static CgStmt *st_cset_self(const char *fname, CgExpr *rhs) {
    CgStmt *s = calloc(1, sizeof(*s));
    s->kind = CG_STMT_CLASS_FIELD_SET;
    s->u.class_field_set.is_self = true;
    s->u.class_field_set.class_idx = -1;
    s->u.class_field_set.field_name = fname;
    s->u.class_field_set.rhs = rhs;
    return s;
}

/* Emit a standard allocating class init matching Box/SubBox/FinalBox */
static void emit_class_init_fn(CgModule *mod, int cidx, const char *init_sym,
                               const char *const *fnames, const CgType *ftys, int nf) {
    (void)fnames;
    CgFuncDesc id;
    memset(&id, 0, sizeof(id));
    id.name = "init";
    id.mangled_sym = init_sym;
    id.owner_struct_idx = -1;
    id.is_public = true;
    id.ret_ty = cg_ty_class(cidx);
    CgExpr *ci = calloc(1, sizeof(*ci));
    ci->kind = CG_EXPR_CLASS_INIT;
    ci->type = cg_ty_class(cidx);
    ci->u.class_init.class_idx = cidx;
    ci->u.class_init.nargs = nf;
    for (int i = 0; i < nf; i++) {
        static const char *pnames[8] = { "p0", "p1", "p2", "p3", "p4", "p5", "p6", "p7" };
        id.params[i].name = pnames[i];
        id.params[i].type = ftys[i];
        ci->u.class_init.args[i] = ex_var(pnames[i], ftys[i]);
    }
    id.nparams = nf;
    id.body = st_ret(ci);
    assert(cg_emit_func(mod, &id));

    /* Also emit designated (non-allocating) init `cfc`, which swiftc -O calls
     * after inlining swift_allocObject. Incoming: x20 = uninitialized self, params in regs.
     * Transfers +1 ownership of String params straight into [x20 + off] and returns x20. */
    size_t slen = strlen(init_sym);
    if (slen >= 3 && strcmp(init_sym + slen - 3, "cfC") == 0) {
        char cfc_sym[CG_SYM_CAP];
        snprintf(cfc_sym, sizeof(cfc_sym), "%.*scfc", (int)(slen - 3), init_sym);
        MeBuilder *m = &mod->me;
        int t = mod->secs.text;
        cg_emit_align_text(mod);
        me_def_here(m, cfc_sym, t, true, false, false);
        int gp = 0;
        for (int i = 0; i < nf; i++) {
            CgType actual_ty;
            int foff = cg_fn_class_field_offset(cidx, fnames[i], &actual_ty);
            assert(foff >= 0);
            if (ftys[i].kind == CG_TY_INT) {
                me_emit_u32(m, t, me_str_x_imm(gp++, 20, (size_t)foff));
            } else if (ftys[i].kind == CG_TY_BOOL) {
                me_emit_u32(m, t, 0x12000000u | ((uint32_t)gp << 5) | (uint32_t)gp); /* and wN, wN, #1 */
                me_emit_u32(m, t, me_strb_imm(gp++, 20, (size_t)foff));
            } else if (ftys[i].kind == CG_TY_STRING) {
                me_emit_u32(m, t, me_str_x_imm(gp++, 20, (size_t)foff));
                me_emit_u32(m, t, me_str_x_imm(gp++, 20, (size_t)(foff + 8)));
            } else {
                assert(0 && "unsupported field type in test cfc helper");
            }
        }
        me_emit_u32(m, t, me_mov_x(0, 20));
        me_emit_u32(m, t, 0xD65F03C0u); /* ret */
    }
}

int main(void) {
    printf("=== test_wave22c ===\n");
    int pid = (int)getpid();
    char dir[256], obj[320], cmd[512], out[16384];
    snprintf(dir, sizeof(dir), "/tmp/w22c_test_%d", pid);
    snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s", dir, dir);
    assert(system(cmd) == 0);

    /* =====================================================================
     * 1, 2, 3. Non-final class Box, subclass SubBox, and lean final FinalBox
     * ===================================================================== */
    {
        CgModule mod;
        cg_fn_clear_ext_registry(NULL);
        cg_mod_init(&mod, "W22C");

        /* Non-final root class Box */
        CgClassDesc box_d;
        memset(&box_d, 0, sizeof(box_d));
        box_d.name = "Box";
        box_d.super_class_idx = -1;
        box_d.is_final = false;
        box_d.is_public = true;
        box_d.fields[0] = (CgField){ "id", cg_ty_int(), 0, false };
        box_d.fields[1] = (CgField){ "count", cg_ty_int(), 0, true };
        box_d.fields[2] = (CgField){ "flag", cg_ty_bool(), 0, true };
        box_d.fields[3] = (CgField){ "name", cg_ty_string(), 0, true };
        box_d.fields[4] = (CgField){ "tag", cg_ty_string(), 0, false };
        box_d.nfields = 5;
        int box_idx = cg_fn_add_class(&mod, &box_d);
        assert(box_idx >= 0);

        const char *box_fnames[5] = { "id", "count", "flag", "name", "tag" };
        CgType box_ftys[5] = { cg_ty_int(), cg_ty_int(), cg_ty_bool(), cg_ty_string(), cg_ty_string() };
        const char *box_init_sym = "_$s4W22C3BoxC2id5count4flag4name3tagACSi_SiSbS2StcfC";
        const char *box_bump_sym = "_$s4W22C3BoxC4bumpyS2iF";

        box_d.methods[0] = (CgClassMethodDesc){
            .name = "init", .sym = box_init_sym, .nparams = 0, .ret_ty = cg_ty_class(box_idx), .body = NULL
        };
        CgStmt *bump_stmts[2];
        bump_stmts[0] = st_cset_self("count", ex_bin(CG_OP_ADD,
            ex_cfield(ex_self(cg_ty_class(box_idx)), "count", cg_ty_int()),
            ex_var("d", cg_ty_int()), cg_ty_int()));
        bump_stmts[1] = st_ret(ex_cfield(ex_self(cg_ty_class(box_idx)), "count", cg_ty_int()));
        box_d.methods[1] = (CgClassMethodDesc){
            .name = "bump", .sym = box_bump_sym,
            .params = { { "d", NULL, cg_ty_int() } }, .nparams = 1,
            .ret_ty = cg_ty_int(), .body = st_block(bump_stmts, 2)
        };
        box_d.nmethods = 2;
        box_idx = cg_fn_add_class(&mod, &box_d);
        assert(cg_emit_class(&mod, box_idx));
        emit_class_init_fn(&mod, box_idx, box_init_sym, box_fnames, box_ftys, 5);

        /* Verify exact Swift 6.4.4 vtable slot offsets on Box! */
        check(cg_fn_class_prop_vtable_slot(box_idx, "id", 0) == -1, "let_prop_has_no_vtable_slot");
        check(cg_fn_class_prop_vtable_slot(box_idx, "tag", 0) == -1, "let_string_has_no_vtable_slot");
        check(cg_fn_class_prop_vtable_slot(box_idx, "count", 0) == 120, "box_count_vg_slot_120");
        check(cg_fn_class_prop_vtable_slot(box_idx, "count", 1) == 128, "box_count_vs_slot_128");
        check(cg_fn_class_prop_vtable_slot(box_idx, "count", 2) == 136, "box_count_vM_slot_136");
        check(cg_fn_class_prop_vtable_slot(box_idx, "flag", 0) == 144, "box_flag_vg_slot_144");
        check(cg_fn_class_prop_vtable_slot(box_idx, "flag", 1) == 152, "box_flag_vs_slot_152");
        check(cg_fn_class_prop_vtable_slot(box_idx, "flag", 2) == 160, "box_flag_vM_slot_160");
        check(cg_fn_class_prop_vtable_slot(box_idx, "name", 0) == 168, "box_name_vg_slot_168");
        check(cg_fn_class_prop_vtable_slot(box_idx, "name", 1) == 176, "box_name_vs_slot_176");
        check(cg_fn_class_prop_vtable_slot(box_idx, "name", 2) == 184, "box_name_vM_slot_184");
        check(cg_fn_class_method_vtable_slot(box_idx, "init") == 192, "box_init_slot_192");
        check(cg_fn_class_method_vtable_slot(box_idx, "bump") == 200, "box_bump_slot_200");

        /* Non-final subclass SubBox: Box */
        CgClassDesc sub_d;
        memset(&sub_d, 0, sizeof(sub_d));
        sub_d.name = "SubBox";
        sub_d.super_class_idx = box_idx;
        sub_d.is_final = false;
        sub_d.is_public = true;
        sub_d.fields[0] = (CgField){ "extra", cg_ty_int(), 0, true };
        sub_d.nfields = 1;
        int sub_idx = cg_fn_add_class(&mod, &sub_d);
        assert(sub_idx >= 0);

        const char *sub_fnames[6] = { "id", "count", "flag", "name", "tag", "extra" };
        CgType sub_ftys[6] = { cg_ty_int(), cg_ty_int(), cg_ty_bool(), cg_ty_string(), cg_ty_string(), cg_ty_int() };
        const char *sub_init_sym = "_$s4W22C6SubBoxC2id5count4flag4name3tag5extraACSi_SiSbS2SSitcfC";
        const char *sub_bump_sym = "_$s4W22C6SubBoxC4bumpyS2iF";

        CgStmt *sbump_stmts[2];
        sbump_stmts[0] = st_cset_self("count", ex_bin(CG_OP_ADD,
            ex_cfield(ex_self(cg_ty_class(sub_idx)), "count", cg_ty_int()),
            ex_bin(CG_OP_ADD, ex_var("d", cg_ty_int()),
                   ex_cfield(ex_self(cg_ty_class(sub_idx)), "extra", cg_ty_int()), cg_ty_int()),
            cg_ty_int()));
        sbump_stmts[1] = st_ret(ex_cfield(ex_self(cg_ty_class(sub_idx)), "count", cg_ty_int()));
        sub_d.methods[0] = (CgClassMethodDesc){
            .name = "bump", .sym = sub_bump_sym, .is_override = true,
            .params = { { "d", NULL, cg_ty_int() } }, .nparams = 1,
            .ret_ty = cg_ty_int(), .body = st_block(sbump_stmts, 2)
        };
        sub_d.methods[1] = (CgClassMethodDesc){
            .name = "init", .sym = sub_init_sym, .nparams = 0, .ret_ty = cg_ty_class(sub_idx), .body = NULL
        };
        sub_d.nmethods = 2;
        sub_idx = cg_fn_add_class(&mod, &sub_d);
        assert(cg_emit_class(&mod, sub_idx));
        emit_class_init_fn(&mod, sub_idx, sub_init_sym, sub_fnames, sub_ftys, 6);

        check(cg_fn_class_prop_vtable_slot(sub_idx, "count", 0) == 120, "sub_inherits_count_vg_120");
        check(cg_fn_class_prop_vtable_slot(sub_idx, "extra", 0) == 216, "sub_extra_vg_216");
        check(cg_fn_class_method_vtable_slot(sub_idx, "bump") == 200, "sub_bump_overrides_200");

        /* Final class FinalBox (must stay lean — NO vg/vs/vM vtable slots!) */
        CgClassDesc fin_d;
        memset(&fin_d, 0, sizeof(fin_d));
        fin_d.name = "FinalBox";
        fin_d.super_class_idx = -1;
        fin_d.is_final = true;
        fin_d.is_public = true;
        fin_d.fields[0] = (CgField){ "num", cg_ty_int(), 0, true };
        fin_d.fields[1] = (CgField){ "label", cg_ty_string(), 0, true };
        fin_d.nfields = 2;
        int fin_idx = cg_fn_add_class(&mod, &fin_d);
        assert(fin_idx >= 0);

        const char *fin_fnames[2] = { "num", "label" };
        CgType fin_ftys[2] = { cg_ty_int(), cg_ty_string() };
        const char *fin_init_sym = "_$s4W22C8FinalBoxC3num5labelACSi_SStcfC";
        fin_d.methods[0] = (CgClassMethodDesc){
            .name = "init", .sym = fin_init_sym, .nparams = 0, .ret_ty = cg_ty_class(fin_idx), .body = NULL
        };
        fin_d.nmethods = 1;
        fin_idx = cg_fn_add_class(&mod, &fin_d);
        assert(cg_emit_class(&mod, fin_idx));
        emit_class_init_fn(&mod, fin_idx, fin_init_sym, fin_fnames, fin_ftys, 2);

        check(cg_fn_class_prop_vtable_slot(fin_idx, "num", 0) == -1, "final_class_no_vg_slot");
        check(cg_fn_class_prop_vtable_slot(fin_idx, "label", 1) == -1, "final_class_no_vs_slot");
        check(cg_fn_class_method_vtable_slot(fin_idx, "init") == 96, "final_class_lean_init_slot_96");

        snprintf(obj, sizeof(obj), "%s/classes.o", dir);
        assert(cg_mod_write_obj(&mod, obj, CG_PLAT_MACOS));
        cg_mod_free(&mod);

        /* Verify emitted symbols */
        snprintf(cmd, sizeof(cmd), "nm -m %s 2>&1", obj);
        assert(run_cmd_capture(cmd, out, sizeof(out)) == 0);
        check(strstr(out, "_$s4W22C3BoxC5countSivg") != NULL, "nm_box_count_vg");
        check(strstr(out, "_$s4W22C3BoxC5countSivs") != NULL, "nm_box_count_vs");
        check(strstr(out, "_$s4W22C3BoxC5countSivM") != NULL, "nm_box_count_vM");
        check(strstr(out, "_$s4W22C3BoxC5countSivgTq") != NULL, "nm_box_count_vgTq");
        check(strstr(out, "_$s4W22C3BoxC5countSivpWvd") != NULL, "nm_box_count_vpWvd");
        check(strstr(out, "_$s4W22C3BoxC4nameSSvg") != NULL, "nm_box_name_vg");
        check(strstr(out, "_$s4W22C3BoxC4nameSSvs") != NULL, "nm_box_name_vs");
        check(strstr(out, "_$s4W22C3BoxC4nameSSvM") != NULL, "nm_box_name_vM");
        check(strstr(out, "_$s4W22C8FinalBoxC3numSivg") == NULL, "nm_final_no_vg");

        const char *cls_if =
            "public class Box {\n"
            "    public let id: Int\n"
            "    public var count: Int\n"
            "    public var flag: Bool\n"
            "    public var name: String\n"
            "    public let tag: String\n"
            "    public init(id: Int, count: Int, flag: Bool, name: String, tag: String) {\n"
            "        self.id = id; self.count = count; self.flag = flag; self.name = name; self.tag = tag\n"
            "    }\n"
            "    public func bump(_ d: Int) -> Int { count += d; return count }\n"
            "}\n"
            "public class SubBox: Box {\n"
            "    public var extra: Int\n"
            "    public init(id: Int, count: Int, flag: Bool, name: String, tag: String, extra: Int) {\n"
            "        self.extra = extra\n"
            "        super.init(id: id, count: count, flag: flag, name: name, tag: tag)\n"
            "    }\n"
            "    public override func bump(_ d: Int) -> Int { count += d + extra; return count }\n"
            "}\n"
            "public final class FinalBox {\n"
            "    public var num: Int\n"
            "    public var label: String\n"
            "    public init(num: Int, label: String) { self.num = num; self.label = label }\n"
            "}\n";

        const char *cls_caller =
            "import W22C\n"
            "let b = Box(id: 7, count: 10, flag: false, name: \"alpha\", tag: \"fixed\")\n"
            "b.count += 5\n"
            "b.flag = !b.flag\n"
            "b.name = b.name + \"-heap-updated-string\"\n"
            "let afterBump = b.bump(3)\n"
            "for i in 0..<200 {\n"
            "    b.name = \"iter-\\(i)-xxxxxxxxxxxxxxxxxxxx\"\n"
            "}\n"
            "let s: Box = SubBox(id: 1, count: 20, flag: true, name: \"sub\", tag: \"t\", extra: 4)\n"
            "s.count += 2\n"
            "let subBump = s.bump(3)\n"
            "let sb = s as! SubBox\n"
            "sb.extra = 10\n"
            "let subBump2 = sb.bump(1)\n"
            "let f = FinalBox(num: 9, label: \"lean\")\n"
            "f.num += 1\n"
            "f.label = f.label + \"-ok-long-string-val\"\n"
            "print(b.id, b.count, b.flag, b.tag, afterBump, b.name, subBump, subBump2, sb.extra, f.num, f.label)\n";

        const char *cls_expected =
            "7 18 true fixed 18 iter-199-xxxxxxxxxxxxxxxxxxxx 29 40 10 10 lean-ok-long-string-val\n";

        run_swiftc_hybrid(dir, "W22C", "-O", obj, cls_if, cls_caller, cls_expected, "nonfinal_and_subclass_live", true);
        run_swiftc_hybrid(dir, "W22C", "-Onone", obj, cls_if, cls_caller, cls_expected, "nonfinal_and_subclass_live", true);
    }

    /* =====================================================================
     * 4. Static constants & mutable statics + swift_once single-init proof
     * ===================================================================== */
    {
        CgModule mod;
        cg_fn_clear_ext_registry(NULL);
        cg_mod_init(&mod, "W22S");

        CgStructDesc pair_d;
        memset(&pair_d, 0, sizeof(pair_d));
        pair_d.name = "Pair";
        pair_d.is_public = true;
        pair_d.fields[0] = (CgField){ "x", cg_ty_int(), 0, true };
        pair_d.fields[1] = (CgField){ "y", cg_ty_int(), 0, true };
        pair_d.nfields = 2;
        int pair_idx = cg_mod_add_struct(&mod, &pair_d);
        assert(pair_idx >= 0);
        assert(cg_emit_struct_accessors(&mod, pair_idx));
        assert(cg_fn_emit_struct_metadata(&mod, pair_idx));

        int64_t pair_bytes[2] = { 11, 22 };
        char vau_tok[CG_SYM_CAP] = {0}, vg_tok[CG_SYM_CAP] = {0}, vpz_cnt[CG_SYM_CAP] = {0};

        /* Struct Config statics */
        assert(cg_fn_emit_static_const(&mod, &(CgStaticConstDesc){
            .owner_kind = CG_OWNER_STRUCT, .owner_name = "Config", .prop_name = "maxRetries",
            .type = cg_ty_int(), .is_var = false, .is_public = true,
            .init_kind = CG_STATIC_INIT_CONST, .int_val = 3,
        }));
        assert(cg_fn_emit_static_const(&mod, &(CgStaticConstDesc){
            .owner_kind = CG_OWNER_STRUCT, .owner_name = "Config", .prop_name = "activeCount",
            .type = cg_ty_int(), .is_var = true, .is_public = true,
            .init_kind = CG_STATIC_INIT_CONST, .int_val = 10,
        }));
        assert(cg_fn_emit_static_const(&mod, &(CgStaticConstDesc){
            .owner_kind = CG_OWNER_STRUCT, .owner_name = "Config", .prop_name = "enabled",
            .type = cg_ty_bool(), .is_var = false, .is_public = true,
            .init_kind = CG_STATIC_INIT_CONST, .int_val = 1,
        }));
        assert(cg_fn_emit_static_const(&mod, &(CgStaticConstDesc){
            .owner_kind = CG_OWNER_STRUCT, .owner_name = "Config", .prop_name = "ratio",
            .type = cg_ty_double(), .is_var = false, .is_public = true,
            .init_kind = CG_STATIC_INIT_CONST, .double_val = 2.5,
        }));
        assert(cg_fn_emit_static_const(&mod, &(CgStaticConstDesc){
            .owner_kind = CG_OWNER_STRUCT, .owner_name = "Config", .prop_name = "scale",
            .type = cg_ty_cgfloat(), .is_var = false, .is_public = true,
            .init_kind = CG_STATIC_INIT_CONST, .double_val = 1.75,
        }));
        assert(cg_fn_emit_static_const(&mod, &(CgStaticConstDesc){
            .owner_kind = CG_OWNER_STRUCT, .owner_name = "Config", .prop_name = "port",
            .type = cg_ty_uint16(), .is_var = false, .is_public = true,
            .init_kind = CG_STATIC_INIT_CONST, .int_val = 8080,
        }));
        assert(cg_fn_emit_static_const(&mod, &(CgStaticConstDesc){
            .owner_kind = CG_OWNER_STRUCT, .owner_name = "Config", .prop_name = "delta",
            .type = cg_ty_int32(), .is_var = false, .is_public = true,
            .init_kind = CG_STATIC_INIT_CONST, .int_val = -42,
        }));
        assert(cg_fn_emit_static_const(&mod, &(CgStaticConstDesc){
            .owner_kind = CG_OWNER_STRUCT, .owner_name = "Config", .prop_name = "shortTag",
            .type = cg_ty_string(), .is_var = false, .is_public = true,
            .init_kind = CG_STATIC_INIT_CONST, .str_val = "ok",
        }));
        assert(cg_fn_emit_static_const(&mod, &(CgStaticConstDesc){
            .owner_kind = CG_OWNER_STRUCT, .owner_name = "Config", .prop_name = "longTag",
            .type = cg_ty_string(), .is_var = false, .is_public = true,
            .init_kind = CG_STATIC_INIT_CONST, .str_val = "this is a long heap-allocated static string literal",
        }));
        assert(cg_fn_emit_static_const(&mod, &(CgStaticConstDesc){
            .owner_kind = CG_OWNER_STRUCT, .owner_name = "Pair", .prop_name = "origin",
            .type = cg_ty_struct(&mod, pair_idx), .is_var = false, .is_public = true,
            .init_kind = CG_STATIC_INIT_CONST, .raw_bytes = (const uint8_t *)pair_bytes,
        }));

        /* Enum Theme statics */
        assert(cg_fn_emit_static_const(&mod, &(CgStaticConstDesc){
            .owner_kind = CG_OWNER_ENUM, .owner_name = "Theme", .prop_name = "defaultMode",
            .type = cg_ty_int(), .is_var = false, .is_public = true,
            .init_kind = CG_STATIC_INIT_CONST, .int_val = 2,
        }));
        assert(cg_fn_emit_static_const(&mod, &(CgStaticConstDesc){
            .owner_kind = CG_OWNER_ENUM, .owner_name = "Theme", .prop_name = "accent",
            .type = cg_ty_string(), .is_var = true, .is_public = true,
            .init_kind = CG_STATIC_INIT_CONST, .str_val = "teal",
        }));

        /* Class AppState statics: counter + lazy swift_once token that bumps counter exactly once */
        assert(cg_fn_emit_static_const(&mod, &(CgStaticConstDesc){
            .owner_kind = CG_OWNER_CLASS, .owner_name = "AppState", .prop_name = "initCalls",
            .type = cg_ty_int(), .is_var = true, .is_public = true,
            .init_kind = CG_STATIC_INIT_CONST, .int_val = 0,
            .out_vpz_sym = vpz_cnt, .out_vpz_cap = sizeof(vpz_cnt),
        }));
        CgStmt *bump_once = st_expr(ex_call1("_$s4W22S8AppStateC9initCallsSivsZ",
            ex_bin(CG_OP_ADD, ex_call0("_$s4W22S8AppStateC9initCallsSivgZ", cg_ty_int()), ex_int(1), cg_ty_int()),
            cg_ty_int(), cg_ty_void()));
        assert(cg_fn_emit_static_const(&mod, &(CgStaticConstDesc){
            .owner_kind = CG_OWNER_CLASS, .owner_name = "AppState", .prop_name = "lazyToken",
            .type = cg_ty_string(), .is_var = false, .is_public = true,
            .init_kind = CG_STATIC_INIT_LAZY_ONCE,
            .init_stmts = bump_once,
            .init_expr = ex_str("tok-computed-exactly-once"),
            .out_vau_sym = vau_tok, .out_vau_cap = sizeof(vau_tok),
            .out_vg_sym = vg_tok, .out_vg_cap = sizeof(vg_tok),
        }));

        check(strcmp(vg_tok, "_$s4W22S8AppStateC9lazyTokenSSvgZ") == 0, "static_lazy_vgZ_mangling");
        check(strcmp(vau_tok, "_$s4W22S8AppStateC9lazyTokenSSvau") == 0, "static_lazy_vau_mangling");
        check(strcmp(vpz_cnt, "_$s4W22S8AppStateC9initCallsSivpZ") == 0, "static_class_vpZ_mangling");

        snprintf(obj, sizeof(obj), "%s/statics.o", dir);
        assert(cg_mod_write_obj(&mod, obj, CG_PLAT_MACOS));
        cg_mod_free(&mod);

        snprintf(cmd, sizeof(cmd), "nm -m %s 2>&1", obj);
        assert(run_cmd_capture(cmd, out, sizeof(out)) == 0);
        check(strstr(out, "_$s4W22S8AppStateC9lazyToken_Wz") != NULL, "nm_swift_once_Wz");
        check(strstr(out, "_$s4W22S8AppStateC9lazyToken_WZ") != NULL, "nm_swift_once_WZ");
        check(strstr(out, "_$s4W22S6ConfigV7longTag_Wz") != NULL, "nm_long_string_autopromoted_Wz");
        check(strstr(out, "_$s4W22S4PairV6originACvpZ") != NULL, "nm_struct_self_type_ACvpZ");
        check(strstr(out, "_$s4W22S5ThemeO6accentSSvMZ") != NULL, "nm_enum_static_var_vMZ");

        const char *st_if =
            "import CoreGraphics\n"
            "public struct Pair {\n"
            "    public var x: Int\n"
            "    public var y: Int\n"
            "    public static let origin: Pair = Pair(x: 11, y: 22)\n"
            "}\n"
            "public struct Config {\n"
            "    public static let maxRetries: Int = 3\n"
            "    public static var activeCount: Int = 10\n"
            "    public static let enabled: Bool = true\n"
            "    public static let ratio: Double = 2.5\n"
            "    public static let scale: CGFloat = 1.75\n"
            "    public static let port: UInt16 = 8080\n"
            "    public static let delta: Int32 = -42\n"
            "    public static let shortTag: String = \"ok\"\n"
            "    public static let longTag: String = \"this is a long heap-allocated static string literal\"\n"
            "}\n"
            "public enum Theme {\n"
            "    case dark\n"
            "    public static let defaultMode: Int = 2\n"
            "    public static var accent: String = \"teal\"\n"
            "}\n"
            "public class AppState {\n"
            "    public static var initCalls: Int = 0\n"
            "    public static let lazyToken: String = \"\"\n"
            "}\n";

        const char *st_caller =
            "import W22S\n"
            "Config.activeCount += 5\n"
            "Theme.accent = \"cobalt-updated-string\"\n"
            "var acc = \"\"\n"
            "for _ in 0..<20 {\n"
            "    acc = AppState.lazyToken\n"
            "}\n"
            "print(Config.maxRetries, Config.activeCount, Config.enabled, Config.ratio, Config.scale, Config.port, Config.delta, Config.shortTag, Config.longTag.count, Pair.origin.x, Pair.origin.y, Theme.defaultMode, Theme.accent, acc, AppState.initCalls)\n";

        const char *st_expected =
            "3 15 true 2.5 1.75 8080 -42 ok 51 11 22 2 cobalt-updated-string tok-computed-exactly-once 1\n";

        run_swiftc_hybrid(dir, "W22S", "-O", obj, st_if, st_caller, st_expected, "statics_and_swift_once_live", true);
        run_swiftc_hybrid(dir, "W22S", "-Onone", obj, st_if, st_caller, st_expected, "statics_and_swift_once_live", true);
    }

    /* =====================================================================
     * 5. Extension methods & computed getters (String, Int, URL, CGSize)
     * ===================================================================== */
    {
        CgModule mod;
        cg_fn_clear_ext_registry(NULL);
        cg_mod_init(&mod, "W22E");

        char sym_s_len[CG_SYM_CAP] = {0}, sym_s_rep[CG_SYM_CAP] = {0}, sym_s_tag[CG_SYM_CAP] = {0};
        char sym_i_dbl[CG_SYM_CAP] = {0}, sym_i_scl[CG_SYM_CAP] = {0}, sym_i_add[CG_SYM_CAP] = {0}, sym_i_tri[CG_SYM_CAP] = {0};
        char sym_u_host[CG_SYM_CAP] = {0}, sym_cg_area[CG_SYM_CAP] = {0}, sym_cg_scl[CG_SYM_CAP] = {0};

        /* extension String { var isLong: Bool { self.count > 5 } } */
        assert(cg_fn_emit_ext_getter(&mod, &(CgExtMethodDesc){
            .ext_module_name = "Swift", .ext_type_name = "String", .self_ty = cg_ty_string(),
            .name = "isLong", .ret_ty = cg_ty_bool(), .is_public = true,
            .body = st_ret(ex_bin(CG_OP_GT, ex_strlen(ex_self(cg_ty_string())), ex_int(5), cg_ty_bool())),
            .out_sym = sym_s_len, .out_sym_cap = sizeof(sym_s_len),
        }));

        /* extension String { func repeatedTwice() -> String { self + self } } */
        assert(cg_fn_emit_ext_method(&mod, &(CgExtMethodDesc){
            .ext_module_name = "Swift", .ext_type_name = "String", .self_ty = cg_ty_string(),
            .name = "repeatedTwice", .ret_ty = cg_ty_string(), .is_public = true,
            .body = st_ret(ex_bin(CG_OP_ADD, ex_self(cg_ty_string()), ex_self(cg_ty_string()), cg_ty_string())),
            .out_sym = sym_s_rep, .out_sym_cap = sizeof(sym_s_rep),
        }));

        /* extension String { func tagWith(_ suffix: String) -> String { self + ":" + suffix } } */
        assert(cg_fn_emit_ext_method(&mod, &(CgExtMethodDesc){
            .ext_module_name = "Swift", .ext_type_name = "String", .self_ty = cg_ty_string(),
            .name = "tagWith",
            .params = { { "suffix", "_", cg_ty_string() } }, .nparams = 1,
            .ret_ty = cg_ty_string(), .is_public = true,
            .body = st_ret(ex_bin(CG_OP_ADD,
                ex_bin(CG_OP_ADD, ex_self(cg_ty_string()), ex_str(":"), cg_ty_string()),
                ex_var("suffix", cg_ty_string()), cg_ty_string())),
            .out_sym = sym_s_tag, .out_sym_cap = sizeof(sym_s_tag),
        }));

        /* extension Int { var doubled: Int { self * 2 } } */
        assert(cg_fn_emit_ext_getter(&mod, &(CgExtMethodDesc){
            .ext_module_name = "Swift", .ext_type_name = "Int", .self_ty = cg_ty_int(),
            .name = "doubled", .ret_ty = cg_ty_int(), .is_public = true,
            .body = st_ret(ex_bin(CG_OP_MUL, ex_self(cg_ty_int()), ex_int(2), cg_ty_int())),
            .out_sym = sym_i_dbl, .out_sym_cap = sizeof(sym_i_dbl),
        }));

        /* extension Int { func scaled(by k: Int) -> Int { self * k } } */
        assert(cg_fn_emit_ext_method(&mod, &(CgExtMethodDesc){
            .ext_module_name = "Swift", .ext_type_name = "Int", .self_ty = cg_ty_int(),
            .name = "scaled",
            .params = { { "k", "by", cg_ty_int() } }, .nparams = 1,
            .ret_ty = cg_ty_int(), .is_public = true,
            .body = st_ret(ex_bin(CG_OP_MUL, ex_self(cg_ty_int()), ex_var("k", cg_ty_int()), cg_ty_int())),
            .out_sym = sym_i_scl, .out_sym_cap = sizeof(sym_i_scl),
        }));

        /* extension Int { func addOffset(_ n: Int) -> Int { self + n } } */
        assert(cg_fn_emit_ext_method(&mod, &(CgExtMethodDesc){
            .ext_module_name = "Swift", .ext_type_name = "Int", .self_ty = cg_ty_int(),
            .name = "addOffset",
            .params = { { "n", "_", cg_ty_int() } }, .nparams = 1,
            .ret_ty = cg_ty_int(), .is_public = true,
            .body = st_ret(ex_bin(CG_OP_ADD, ex_self(cg_ty_int()), ex_var("n", cg_ty_int()), cg_ty_int())),
            .out_sym = sym_i_add, .out_sym_cap = sizeof(sym_i_add),
        }));

        /* extension Int { static func triple(_ x: Int) -> Int { x * 3 } } */
        assert(cg_fn_emit_ext_method(&mod, &(CgExtMethodDesc){
            .ext_module_name = "Swift", .ext_type_name = "Int", .is_static = true,
            .name = "triple",
            .params = { { "x", "_", cg_ty_int() } }, .nparams = 1,
            .ret_ty = cg_ty_int(), .is_public = true,
            .body = st_ret(ex_bin(CG_OP_MUL, ex_var("x", cg_ty_int()), ex_int(3), cg_ty_int())),
            .out_sym = sym_i_tri, .out_sym_cap = sizeof(sym_i_tri),
        }));

        /* Verify exact Swift 6.4.4 extension mangling for Foundation.URL & __C.CGSize */
        int url_oi = cg_fn_add_opaque_val(&mod, &(CgOpaqueValDesc){
            .module_name = "Foundation", .name = "URL", .size = 16, .align = 8, .stride = 16,
            .is_pod = false, .is_indirect = true, .metadata_sym = "_$s10Foundation3URLVMa"
        });
        int cgs_oi = cg_fn_add_opaque_val(&mod, &(CgOpaqueValDesc){
            .module_name = "CoreGraphics", .name = "CGSize", .size = 16, .align = 8, .stride = 16,
            .is_pod = true, .is_indirect = false, .gp_slots = 0, .fp_slots = 2,
            .metadata_sym = "_$sSo6CGSizeVMa"
        });
        assert(cg_fn_emit_ext_getter(&mod, &(CgExtMethodDesc){
            .ext_module_name = "Foundation", .ext_type_name = "URL", .self_ty = cg_ty_opaque_val(url_oi),
            .name = "hasHost", .ret_ty = cg_ty_bool(), .is_public = true,
            .body = st_ret(ex_int(1)),
            .out_sym = sym_u_host, .out_sym_cap = sizeof(sym_u_host),
        }));
        assert(cg_fn_emit_ext_getter(&mod, &(CgExtMethodDesc){
            .ext_module_name = "__C", .ext_type_name = "CGSize", .self_ty = cg_ty_opaque_val(cgs_oi),
            .name = "area", .ret_ty = cg_ty_cgfloat(), .is_public = true,
            .body = st_ret(ex_cgfloat(0.0)),
            .out_sym = sym_cg_area, .out_sym_cap = sizeof(sym_cg_area),
        }));
        assert(cg_fn_emit_ext_method(&mod, &(CgExtMethodDesc){
            .ext_module_name = "__C", .ext_type_name = "CGSize", .self_ty = cg_ty_opaque_val(cgs_oi),
            .name = "scaled", .params = { { "k", "_", cg_ty_cgfloat() } }, .nparams = 1,
            .ret_ty = cg_ty_opaque_val(cgs_oi), .is_public = true,
            .body = st_ret(ex_self(cg_ty_opaque_val(cgs_oi))),
            .out_sym = sym_cg_scl, .out_sym_cap = sizeof(sym_cg_scl),
        }));

        check(strcmp(sym_s_len, "_$sSS4W22EE6isLongSbvg") == 0, "mangle_ext_string_getter");
        check(strcmp(sym_s_rep, "_$sSS4W22EE13repeatedTwiceSSyF") == 0, "mangle_ext_string_method");
        check(strcmp(sym_s_tag, "_$sSS4W22EE7tagWithyS2SF") == 0, "mangle_ext_string_S2S");
        check(strcmp(sym_i_dbl, "_$sSi4W22EE7doubledSivg") == 0, "mangle_ext_int_getter");
        check(strcmp(sym_i_scl, "_$sSi4W22EE6scaled2byS2i_tF") == 0, "mangle_ext_int_labeled_S2i_tF");
        check(strcmp(sym_i_add, "_$sSi4W22EE9addOffsetyS2iF") == 0, "mangle_ext_int_unlabeled_S2iF");
        check(strcmp(sym_i_tri, "_$sSi4W22EE6tripleyS2iFZ") == 0, "mangle_ext_int_static_FZ");
        check(strcmp(sym_u_host, "_$s10Foundation3URLV4W22EE7hasHostSbvg") == 0, "mangle_ext_foundation_url");
        check(strcmp(sym_cg_area, "_$sSo6CGSizeV4W22EE4area12CoreGraphics7CGFloatVvg") == 0, "mangle_ext_cgsize_area");
        check(strcmp(sym_cg_scl, "_$sSo6CGSizeV4W22EE6scaledyAB12CoreGraphics7CGFloatVF") == 0, "mangle_ext_cgsize_scaled_AB");

        snprintf(obj, sizeof(obj), "%s/exts.o", dir);
        assert(cg_mod_write_obj(&mod, obj, CG_PLAT_MACOS));
        cg_mod_free(&mod);

        const char *ext_if =
            "extension String {\n"
            "    public var isLong: Bool { self.count > 5 }\n"
            "    public func repeatedTwice() -> String { self + self }\n"
            "    public func tagWith(_ suffix: String) -> String { self + \":\" + suffix }\n"
            "}\n"
            "extension Int {\n"
            "    public var doubled: Int { self * 2 }\n"
            "    public func scaled(by k: Int) -> Int { self * k }\n"
            "    public func addOffset(_ n: Int) -> Int { self + n }\n"
            "    public static func triple(_ x: Int) -> Int { x * 3 }\n"
            "}\n";

        const char *ext_caller =
            "import W22E\n"
            "let s1 = \"hi\"\n"
            "let s2 = \"heap-allocated-swift-string\"\n"
            "let n = 11\n"
            "print(s1.isLong, s2.isLong, s1.repeatedTwice(), s2.repeatedTwice().count, s1.tagWith(\"ok\"), s2.tagWith(\"end\").count, n.doubled, n.scaled(by: 4), n.addOffset(9), Int.triple(7))\n";

        const char *ext_expected =
            "false true hihi 54 hi:ok 31 22 44 20 21\n";

        run_swiftc_hybrid(dir, "W22E", "-O", obj, ext_if, ext_caller, ext_expected, "ext_string_int_live", true);
        run_swiftc_hybrid(dir, "W22E", "-Onone", obj, ext_if, ext_caller, ext_expected, "ext_string_int_live", true);
    }

    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    (void)system(cmd);
    printf("\n=== test_wave22c summary: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
