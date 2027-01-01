/*
 * test_wave17c.c -- Verification for Wave-17C codegen_fn capabilities:
 *   1. Non-empty class deinit (fd + fD, stored ARC field release, subclass chaining,
 *      early return, and both before/after cg_emit_class call orders).
 *   2. Dictionary<K, Any> (literal with pre-boxed + auto-boxed values, empty dict,
 *      count, isEmpty, get/Optional<Any>, set/replace/remove-nil, Optional<Any> copy
 *      with balanced ARC, for-in with full/ignored key/val, Int keys, and >24B struct
 *      heap-boxed Any values).
 *   3. Array stdlib methods: first, last, contains (Int/Double/Bool/String), removeAll
 *      (with default and keepingCapacity: true).
 *   4. String stdlib methods: isEmpty (CG_EXPR_STR_IS_EMPTY alias), lowercased,
 *      uppercased, hasPrefix, hasSuffix, contains, Int(str) -> Int? (including
 *      long heap-allocated strings for leak verification).
 *
 * Every generated binary is run under a 5s timeout, compared byte-for-byte against
 * Apple swiftc stdout, and verified with `leaks -atExit` for 0 leaked bytes.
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

static bool link_compare_and_leakcheck(const char *name,
                                       const char *obj_path,
                                       const char *swift_ref_src,
                                       const char *expected_out) {
    char exe_path[128], ref_sw[128], ref_exe[128], cmd[1024];
    char link_out[4096], run_out[4096], ref_out[4096], leak_out[4096];
    char sdk_path[256] = {0};

    snprintf(exe_path, sizeof(exe_path), "/tmp/w17c_%s", name);
    snprintf(ref_sw, sizeof(ref_sw), "/tmp/w17c_%s_ref.swift", name);
    snprintf(ref_exe, sizeof(ref_exe), "/tmp/w17c_%s_ref", name);
    unlink(exe_path);
    unlink(ref_exe);

    run_cmd_capture("xcrun --sdk macosx --show-sdk-path", sdk_path, sizeof(sdk_path));
    size_t sl = strlen(sdk_path);
    while (sl > 0 && (sdk_path[sl - 1] == '\n' || sdk_path[sl - 1] == '\r')) sdk_path[--sl] = '\0';

    snprintf(cmd, sizeof(cmd),
             "clang -arch arm64 -isysroot %s -L %s/usr/lib/swift -Wl,-rpath,/usr/lib/swift "
             "-framework Foundation -framework CoreGraphics %s -lswiftCore -lswiftSwiftOnoneSupport "
             "-lswift_Concurrency -o %s 2>&1",
             sdk_path, sdk_path, obj_path, exe_path);
    int lrc = run_cmd_capture(cmd, link_out, sizeof(link_out));
    if (lrc != 0) {
        printf("[FAIL] %s: link failed:\n%s\n", name, link_out);
        g_fail++;
        return false;
    }

    snprintf(cmd, sizeof(cmd), "perl -e 'alarm 5; exec @ARGV' %s 2>&1", exe_path);
    int rrc = run_cmd_capture(cmd, run_out, sizeof(run_out));
    if (rrc != 0) {
        printf("[FAIL] %s: exit=%d out=%s\n", name, rrc, run_out);
        g_fail++;
        return false;
    }

    if (strcmp(run_out, expected_out) != 0) {
        printf("[FAIL] %s: stdout mismatch vs expected\n  expected:\n%s  got:\n%s\n",
               name, expected_out, run_out);
        g_fail++;
        return false;
    }

    if (swift_ref_src) {
        write_text(ref_sw, swift_ref_src);
        snprintf(cmd, sizeof(cmd),
                 "perl -e 'alarm 15; exec @ARGV' swiftc %s -o %s 2>&1", ref_sw, ref_exe);
        int src = run_cmd_capture(cmd, link_out, sizeof(link_out));
        if (src != 0) {
            printf("[FAIL] %s: swiftc ref compile failed:\n%s\n", name, link_out);
            g_fail++;
            return false;
        }
        snprintf(cmd, sizeof(cmd), "perl -e 'alarm 5; exec @ARGV' %s 2>&1", ref_exe);
        int rrc2 = run_cmd_capture(cmd, ref_out, sizeof(ref_out));
        if (rrc2 != 0 || strcmp(run_out, ref_out) != 0) {
            printf("[FAIL] %s: stdout mismatch vs swiftc (rc=%d)\n  swiftc:\n%s  ours:\n%s\n",
                   name, rrc2, ref_out, run_out);
            g_fail++;
            return false;
        }
    }

    snprintf(cmd, sizeof(cmd),
             "perl -e 'alarm 60; exec @ARGV' leaks -atExit -- %s 2>&1", exe_path);
    int lkrc = run_cmd_capture(cmd, leak_out, sizeof(leak_out));
    if (lkrc != 0 || strstr(leak_out, "0 leaks for 0 total leaked bytes") == NULL) {
        printf("[FAIL] %s: leak check failed (rc=%d):\n%s\n", name, lkrc, leak_out);
        g_fail++;
        return false;
    }

    printf("[PASS] %s (stdout parity + 0 leaked bytes)\n", name);
    g_pass++;
    return true;
}

/* ---- AST builders ---- */
static CgExpr *ex_alloc(CgExprKind k, CgType ty) {
    CgExpr *e = calloc(1, sizeof(CgExpr));
    assert(e != NULL);
    e->kind = k;
    e->type = ty;
    return e;
}

static CgStmt *st_alloc(CgStmtKind k) {
    CgStmt *s = calloc(1, sizeof(CgStmt));
    assert(s != NULL);
    s->kind = k;
    return s;
}

static CgExpr *ex_int(int64_t v) {
    CgExpr *e = ex_alloc(CG_EXPR_INT_LIT, cg_ty_int());
    e->u.int_val = v;
    return e;
}

static CgExpr *ex_dbl(double v) {
    CgExpr *e = ex_alloc(CG_EXPR_DOUBLE_LIT, cg_ty_double());
    e->u.double_val = v;
    return e;
}

static CgExpr *ex_bool(bool v) {
    CgExpr *e = ex_alloc(CG_EXPR_BOOL_LIT, cg_ty_bool());
    e->u.bool_val = v;
    return e;
}

static CgExpr *ex_str(const char *s) {
    CgExpr *e = ex_alloc(CG_EXPR_STRING_LIT, cg_ty_string());
    e->u.str_val.ptr = s;
    e->u.str_val.len = strlen(s);
    return e;
}

static CgExpr *ex_var(const char *name, CgType ty) {
    CgExpr *e = ex_alloc(CG_EXPR_VAR, ty);
    e->u.var_name = name;
    return e;
}

static CgExpr *ex_self(CgType ty) {
    return ex_alloc(CG_EXPR_SELF, ty);
}

static CgExpr *ex_bin(CgBinOp op, CgExpr *l, CgExpr *r, CgType ty) {
    CgExpr *e = ex_alloc(CG_EXPR_BINOP, ty);
    e->u.binop.op = op;
    e->u.binop.lhs = l;
    e->u.binop.rhs = r;
    return e;
}

static CgExpr *ex_print1(CgExpr *arg) {
    CgExpr *e = ex_alloc(CG_EXPR_PRINT, cg_ty_void());
    e->u.print_call.nargs = 1;
    e->u.print_call.args[0] = arg;
    e->u.print_call.arg_tys[0] = arg->type;
    return e;
}

static CgExpr *ex_print2(CgExpr *a0, CgExpr *a1) {
    CgExpr *e = ex_alloc(CG_EXPR_PRINT, cg_ty_void());
    e->u.print_call.nargs = 2;
    e->u.print_call.args[0] = a0;
    e->u.print_call.arg_tys[0] = a0->type;
    e->u.print_call.args[1] = a1;
    e->u.print_call.arg_tys[1] = a1->type;
    return e;
}

static CgExpr *ex_coalesce(CgExpr *opt, CgExpr *fallback) {
    CgExpr *e = ex_alloc(CG_EXPR_COALESCE, fallback->type);
    e->u.coalesce.opt = opt;
    e->u.coalesce.fallback = fallback;
    return e;
}

static CgExpr *ex_box_any(CgExpr *src) {
    CgExpr *e = ex_alloc(CG_EXPR_BOX_ANY, cg_ty_any());
    e->u.box_any.src = src;
    return e;
}

static CgExpr *ex_cast_opt(CgExpr *src, CgType tgt, CgType opt_tgt) {
    CgExpr *e = ex_alloc(CG_EXPR_CAST_AS_OPT, opt_tgt);
    e->u.dyn_cast.src = src;
    e->u.dyn_cast.target_ty = tgt;
    return e;
}

static CgExpr *ex_cast_is(CgExpr *src, CgType tgt) {
    CgExpr *e = ex_alloc(CG_EXPR_CAST_IS, cg_ty_bool());
    e->u.dyn_cast.src = src;
    e->u.dyn_cast.target_ty = tgt;
    return e;
}

static CgStmt *st_expr(CgExpr *e) {
    CgStmt *s = st_alloc(CG_STMT_EXPR);
    s->u.expr = e;
    return s;
}

static CgStmt *st_var(const char *name, CgType ty, CgExpr *init, bool is_var) {
    CgStmt *s = st_alloc(CG_STMT_VAR);
    s->u.var_decl.name = name;
    s->u.var_decl.type = ty;
    s->u.var_decl.init = init;
    s->u.var_decl.is_var = is_var;
    return s;
}

static CgStmt *st_block(CgStmt **arr, int n) {
    CgStmt *s = st_alloc(CG_STMT_BLOCK);
    CgStmt **copy = calloc((size_t)(n > 0 ? n : 1), sizeof(CgStmt *));
    for (int i = 0; i < n; i++) copy[i] = arr[i];
    s->u.block.stmts = copy;
    s->u.block.count = n;
    return s;
}

static CgStmt *st_if(CgExpr *cond, CgStmt *th, CgStmt *el) {
    CgStmt *s = st_alloc(CG_STMT_IF);
    s->u.if_stmt.cond = cond;
    s->u.if_stmt.then_br = th;
    s->u.if_stmt.else_br = el;
    return s;
}

static CgStmt *st_if_let(const char *bind, CgExpr *opt, CgStmt *th, CgStmt *el) {
    CgStmt *s = st_alloc(CG_STMT_IF_LET);
    s->u.if_let.bind_name = bind;
    s->u.if_let.opt_expr = opt;
    s->u.if_let.then_br = th;
    s->u.if_let.else_br = el;
    return s;
}

static CgStmt *st_comp(const char *var, CgBinOp op, CgExpr *rhs) {
    CgStmt *s = st_alloc(CG_STMT_COMPOUND_ASSIGN);
    s->u.comp_assign.var_name = var;
    s->u.comp_assign.op = op;
    s->u.comp_assign.rhs = rhs;
    return s;
}

static CgStmt *st_ret(CgExpr *e) {
    CgStmt *s = st_alloc(CG_STMT_RETURN);
    s->u.ret_expr = e;
    return s;
}

static CgExpr *ex_array_lit(CgType arr_ty, CgExpr **elems, int n) {
    CgExpr *e = ex_alloc(CG_EXPR_ARRAY_LIT, arr_ty);
    CgExpr **copy = calloc((size_t)(n > 0 ? n : 1), sizeof(CgExpr *));
    for (int i = 0; i < n; i++) copy[i] = elems[i];
    e->u.array_lit.elems = copy;
    e->u.array_lit.count = n;
    return e;
}

static CgExpr *ex_dict_lit(CgType dict_ty, CgExpr **keys, CgExpr **vals, int n) {
    CgExpr *e = ex_alloc(CG_EXPR_DICT_LIT, dict_ty);
    CgExpr **kc = calloc((size_t)(n > 0 ? n : 1), sizeof(CgExpr *));
    CgExpr **vc = calloc((size_t)(n > 0 ? n : 1), sizeof(CgExpr *));
    for (int i = 0; i < n; i++) { kc[i] = keys[i]; vc[i] = vals[i]; }
    e->u.dict_lit.keys = kc;
    e->u.dict_lit.vals = vc;
    e->u.dict_lit.count = n;
    return e;
}

/* ---- Test 1: Non-empty class deinit (before/after cg_emit_class, subclass chain, early return) ---- */
static void test_class_deinit_nonempty(void) {
    CgModule mod;
    cg_mod_init(&mod, "W17CDeinit");
    cg_fn_clear_ext_registry(&mod);

    CgType int_arr_ty = cg_ty_array(cg_ty_int());

    CgClassDesc base_d;
    memset(&base_d, 0, sizeof(base_d));
    base_d.name = "Resource";
    base_d.super_class_idx = -1;
    base_d.is_public = true;
    base_d.nfields = 3;
    base_d.fields[0].name = "tag";   base_d.fields[0].type = cg_ty_string(); base_d.fields[0].is_var = true;
    base_d.fields[1].name = "count"; base_d.fields[1].type = cg_ty_int();    base_d.fields[1].is_var = true;
    base_d.fields[2].name = "items"; base_d.fields[2].type = int_arr_ty;     base_d.fields[2].is_var = true;
    int base_idx = cg_fn_add_class(&mod, &base_d);
    assert(base_idx >= 0);
    CgType base_ty = cg_ty_class(base_idx);

    CgExpr *b_tag = ex_alloc(CG_EXPR_CLASS_FIELD, cg_ty_string());
    b_tag->u.class_field.base = ex_self(base_ty);
    b_tag->u.class_field.field_name = "tag";
    CgExpr *b_cnt = ex_alloc(CG_EXPR_CLASS_FIELD, cg_ty_int());
    b_cnt->u.class_field.base = ex_self(base_ty);
    b_cnt->u.class_field.field_name = "count";
    CgStmt *b_stmts[2] = {
        st_expr(ex_print2(ex_str("base_deinit"), b_tag)),
        st_if(ex_bin(CG_OP_GT, b_cnt, ex_int(0), cg_ty_bool()),
              st_expr(ex_print1(ex_str("pos"))),
              NULL),
    };
    /* Emit BEFORE cg_emit_class */
    assert(cg_fn_emit_class_deinit(&mod, base_idx, st_block(b_stmts, 2)));
    assert(cg_emit_class(&mod, base_idx));

    CgClassDesc sub_d;
    memset(&sub_d, 0, sizeof(sub_d));
    sub_d.name = "SubResource";
    sub_d.super_class_idx = base_idx;
    sub_d.is_public = true;
    sub_d.nfields = 1;
    sub_d.fields[0].name = "label"; sub_d.fields[0].type = cg_ty_string(); sub_d.fields[0].is_var = true;
    int sub_idx = cg_fn_add_class(&mod, &sub_d);
    assert(sub_idx >= 0);
    CgType sub_ty = cg_ty_class(sub_idx);

    CgExpr *s_lbl = ex_alloc(CG_EXPR_CLASS_FIELD, cg_ty_string());
    s_lbl->u.class_field.base = ex_self(sub_ty);
    s_lbl->u.class_field.field_name = "label";
    CgStmt *s_stmts[1] = { st_expr(ex_print2(ex_str("sub_deinit"), s_lbl)) };
    /* Emit AFTER cg_emit_class to verify both call orders! */
    assert(cg_emit_class(&mod, sub_idx));
    assert(cg_fn_emit_class_deinit(&mod, sub_idx, st_block(s_stmts, 1)));

    CgClassDesc er_d;
    memset(&er_d, 0, sizeof(er_d));
    er_d.name = "Early";
    er_d.super_class_idx = -1;
    er_d.is_public = true;
    er_d.nfields = 2;
    er_d.fields[0].name = "flag"; er_d.fields[0].type = cg_ty_bool();   er_d.fields[0].is_var = true;
    er_d.fields[1].name = "msg";  er_d.fields[1].type = cg_ty_string(); er_d.fields[1].is_var = true;
    int er_idx = cg_fn_add_class(&mod, &er_d);
    assert(er_idx >= 0);
    CgType er_ty = cg_ty_class(er_idx);

    CgExpr *e_flag = ex_alloc(CG_EXPR_CLASS_FIELD, cg_ty_bool());
    e_flag->u.class_field.base = ex_self(er_ty);
    e_flag->u.class_field.field_name = "flag";
    CgExpr *e_msg = ex_alloc(CG_EXPR_CLASS_FIELD, cg_ty_string());
    e_msg->u.class_field.base = ex_self(er_ty);
    e_msg->u.class_field.field_name = "msg";
    CgStmt *e_stmts[3] = {
        st_expr(ex_print1(e_msg)),
        st_if(e_flag, st_ret(NULL), NULL),
        st_expr(ex_print1(ex_str("unreachable"))),
    };
    assert(cg_fn_emit_class_deinit(&mod, er_idx, st_block(e_stmts, 3)));
    assert(cg_emit_class(&mod, er_idx));

    CgExpr *arr_elems1[3] = { ex_int(1), ex_int(2), ex_int(3) };
    CgExpr *init_r = ex_alloc(CG_EXPR_CLASS_INIT, base_ty);
    init_r->u.class_init.class_idx = base_idx;
    init_r->u.class_init.nargs = 3;
    init_r->u.class_init.args[0] = ex_str("heap_tag_resource_0001");
    init_r->u.class_init.args[1] = ex_int(7);
    init_r->u.class_init.args[2] = ex_array_lit(int_arr_ty, arr_elems1, 3);

    CgExpr *arr_elems2[2] = { ex_int(10), ex_int(20) };
    CgExpr *init_s = ex_alloc(CG_EXPR_CLASS_INIT, sub_ty);
    init_s->u.class_init.class_idx = sub_idx;
    init_s->u.class_init.nargs = 4;
    init_s->u.class_init.args[0] = ex_str("inherited_heap_tag_002");
    init_s->u.class_init.args[1] = ex_int(0);
    init_s->u.class_init.args[2] = ex_array_lit(int_arr_ty, arr_elems2, 2);
    init_s->u.class_init.args[3] = ex_str("subclass_heap_label_03");

    CgExpr *init_e = ex_alloc(CG_EXPR_CLASS_INIT, er_ty);
    init_e->u.class_init.class_idx = er_idx;
    init_e->u.class_init.nargs = 2;
    init_e->u.class_init.args[0] = ex_bool(true);
    init_e->u.class_init.args[1] = ex_str("early_return_heap_msg_4");

    CgExpr *r_count = ex_alloc(CG_EXPR_CLASS_FIELD, cg_ty_int());
    r_count->u.class_field.base = ex_var("r", base_ty);
    r_count->u.class_field.field_name = "count";

    CgStmt *sc_stmts[5] = {
        st_var("r", base_ty, init_r, false),
        st_var("s", sub_ty, init_s, false),
        st_var("e", er_ty, init_e, false),
        st_expr(ex_print1(ex_str("inside_scope"))),
        st_expr(ex_print1(r_count)),
    };

    CgFuncDesc scope_fn;
    memset(&scope_fn, 0, sizeof(scope_fn));
    scope_fn.name = "scope";
    scope_fn.mangled_sym = "_$s10W17CDeinit5scopeyyF";
    scope_fn.ret_ty = cg_ty_void();
    scope_fn.owner_struct_idx = -1;
    scope_fn.is_public = true;
    scope_fn.body = st_block(sc_stmts, 5);
    assert(cg_emit_func(&mod, &scope_fn));

    CgExpr *call_scope = ex_alloc(CG_EXPR_CALL, cg_ty_void());
    call_scope->u.call.sym = scope_fn.mangled_sym;
    call_scope->u.call.ret_ty = cg_ty_void();

    CgStmt *main_stmts[2] = {
        st_expr(call_scope),
        st_expr(ex_print1(ex_str("after_scope"))),
    };
    assert(cg_fn_emit_script_main(&mod, st_block(main_stmts, 2)));
    const char *obj = "/tmp/w17c_class_deinit.o";
    assert(cg_mod_write_obj(&mod, obj, CG_PLAT_MACOS));
    cg_mod_free(&mod);

    const char *swift_ref =
        "class Resource {\n"
        "    var tag: String\n"
        "    var count: Int\n"
        "    var items: [Int]\n"
        "    init(tag: String, count: Int, items: [Int]) { self.tag = tag; self.count = count; self.items = items }\n"
        "    deinit { print(\"base_deinit\", tag); if count > 0 { print(\"pos\") } }\n"
        "}\n"
        "class SubResource: Resource {\n"
        "    var label: String\n"
        "    init(tag: String, count: Int, items: [Int], label: String) { self.label = label; super.init(tag: tag, count: count, items: items) }\n"
        "    deinit { print(\"sub_deinit\", label) }\n"
        "}\n"
        "class Early {\n"
        "    var flag: Bool\n"
        "    var msg: String\n"
        "    init(flag: Bool, msg: String) { self.flag = flag; self.msg = msg }\n"
        "    deinit { print(msg); if flag { return }; print(\"unreachable\") }\n"
        "}\n"
        "func scope() {\n"
        "    let r = Resource(tag: \"heap_tag_resource_0001\", count: 7, items: [1, 2, 3])\n"
        "    let s = SubResource(tag: \"inherited_heap_tag_002\", count: 0, items: [10, 20], label: \"subclass_heap_label_03\")\n"
        "    let e = Early(flag: true, msg: \"early_return_heap_msg_4\")\n"
        "    print(\"inside_scope\")\n"
        "    print(r.count)\n"
        "    _ = (s, e)\n"
        "}\n"
        "scope()\n"
        "print(\"after_scope\")\n";

    const char *expected =
        "inside_scope\n"
        "7\n"
        "early_return_heap_msg_4\n"
        "sub_deinit subclass_heap_label_03\n"
        "base_deinit inherited_heap_tag_002\n"
        "base_deinit heap_tag_resource_0001\n"
        "pos\n"
        "after_scope\n";

    link_compare_and_leakcheck("class_deinit_nonempty", obj, swift_ref, expected);
}

/* ---- Test 2: Dictionary<K, Any> (String & Int keys, big struct heap-box, Optional<Any>, for-in) ---- */
static void test_dict_any_ops(void) {
    CgModule mod;
    cg_mod_init(&mod, "W17CDictAny");
    cg_fn_clear_ext_registry(&mod);

    CgStructDesc big_d;
    memset(&big_d, 0, sizeof(big_d));
    big_d.name = "BigPayload";
    big_d.nfields = 4;
    big_d.fields[0].name = "a"; big_d.fields[0].type = cg_ty_int();    big_d.fields[0].is_var = true;
    big_d.fields[1].name = "b"; big_d.fields[1].type = cg_ty_int();    big_d.fields[1].is_var = true;
    big_d.fields[2].name = "c"; big_d.fields[2].type = cg_ty_int();    big_d.fields[2].is_var = true;
    big_d.fields[3].name = "s"; big_d.fields[3].type = cg_ty_string(); big_d.fields[3].is_var = true;
    int big_idx = cg_mod_add_struct(&mod, &big_d);
    assert(big_idx >= 0);
    assert(cg_fn_emit_struct_metadata(&mod, big_idx));
    CgType big_ty = cg_ty_struct(&mod, big_idx);

    CgType any_ty = cg_ty_any();
    CgType opt_any_ty = cg_ty_optional_value(&mod, any_ty);
    assert(opt_any_ty.size == 32);
    CgType dict_sa_ty = cg_ty_dict(&mod, cg_ty_string(), any_ty);
    CgType dict_ia_ty = cg_ty_dict(&mod, cg_ty_int(), any_ty);
    CgType opt_int_ty = cg_ty_optional(cg_ty_int());
    CgType opt_str_ty = cg_ty_optional(cg_ty_string());
    CgType opt_big_ty = cg_ty_optional_struct(&mod, big_idx);

    CgExpr *big_init = ex_alloc(CG_EXPR_STRUCT_INIT, big_ty);
    big_init->u.struct_init.struct_idx = big_idx;
    big_init->u.struct_init.nargs = 4;
    big_init->u.struct_init.args[0] = ex_int(1);
    big_init->u.struct_init.args[1] = ex_int(2);
    big_init->u.struct_init.args[2] = ex_int(3);
    big_init->u.struct_init.args[3] = ex_str("heap_boxed_big_struct_001");

    CgExpr *empty_lit = ex_dict_lit(dict_sa_ty, NULL, NULL, 0);
    CgExpr *empty_cnt = ex_alloc(CG_EXPR_DICT_COUNT, cg_ty_int());
    empty_cnt->u.dict_operand.dict = ex_var("empty", dict_sa_ty);
    CgExpr *empty_is = ex_alloc(CG_EXPR_DICT_IS_EMPTY, cg_ty_bool());
    empty_is->u.dict_operand.dict = ex_var("empty", dict_sa_ty);

    CgExpr *keys[4] = {
        ex_str("a"),
        ex_str("b"),
        ex_str("c"),
        ex_str("big"),
    };
    CgExpr *vals[4] = {
        ex_box_any(ex_int(42)),                 /* pre-boxed */
        ex_str("heap_value_string_00001"),      /* auto-boxed heap String */
        ex_box_any(ex_dbl(3.5)),                /* pre-boxed Double */
        big_init,                               /* auto-boxed >24B struct */
    };

    CgExpr *d_cnt = ex_alloc(CG_EXPR_DICT_COUNT, cg_ty_int());
    d_cnt->u.dict_operand.dict = ex_var("d", dict_sa_ty);
    CgExpr *d_is = ex_alloc(CG_EXPR_DICT_IS_EMPTY, cg_ty_bool());
    d_is->u.dict_operand.dict = ex_var("d", dict_sa_ty);

    CgExpr *get_a = ex_alloc(CG_EXPR_DICT_GET, opt_any_ty);
    get_a->u.dict_get.dict = ex_var("d", dict_sa_ty);
    get_a->u.dict_get.key = ex_str("a");

    CgExpr *get_b = ex_alloc(CG_EXPR_DICT_GET, opt_any_ty);
    get_b->u.dict_get.dict = ex_var("d", dict_sa_ty);
    get_b->u.dict_get.key = ex_str("b");

    CgExpr *get_big = ex_alloc(CG_EXPR_DICT_GET, opt_any_ty);
    get_big->u.dict_get.dict = ex_var("d", dict_sa_ty);
    get_big->u.dict_get.key = ex_str("big");

    CgExpr *get_miss = ex_alloc(CG_EXPR_DICT_GET, opt_any_ty);
    get_miss->u.dict_get.dict = ex_var("d", dict_sa_ty);
    get_miss->u.dict_get.key = ex_str("missing");

    CgStmt *set_e = st_alloc(CG_STMT_DICT_SET);
    set_e->u.dict_set.var_name = "d";
    set_e->u.dict_set.key = ex_str("e");
    set_e->u.dict_set.value = ex_int(100);

    CgStmt *set_a = st_alloc(CG_STMT_DICT_SET);
    set_a->u.dict_set.var_name = "d";
    set_a->u.dict_set.key = ex_str("a");
    set_a->u.dict_set.value = ex_box_any(ex_str("replaced_heap_string_0002"));

    CgStmt *rem_b = st_alloc(CG_STMT_DICT_SET);
    rem_b->u.dict_set.var_name = "d";
    rem_b->u.dict_set.key = ex_str("b");
    rem_b->u.dict_set.value = NULL;

    CgExpr *get_a2 = ex_alloc(CG_EXPR_DICT_GET, opt_any_ty);
    get_a2->u.dict_get.dict = ex_var("d", dict_sa_ty);
    get_a2->u.dict_get.key = ex_str("a");

    CgStmt *loop1_body_stmts[2] = {
        st_comp("seen", CG_OP_ADD, ex_int(1)),
        st_if_let("iv", ex_cast_opt(ex_var("v", any_ty), cg_ty_int(), opt_int_ty),
                  st_comp("int_sum", CG_OP_ADD, ex_var("iv", cg_ty_int())),
                  NULL),
    };
    CgStmt *loop1 = st_alloc(CG_STMT_FOR_IN_DICT);
    loop1->u.for_in_dict.key_name = "k";
    loop1->u.for_in_dict.val_name = "v";
    loop1->u.for_in_dict.dict_expr = ex_var("d", dict_sa_ty);
    loop1->u.for_in_dict.body = st_block(loop1_body_stmts, 2);

    CgStmt *loop2 = st_alloc(CG_STMT_FOR_IN_DICT);
    loop2->u.for_in_dict.key_name = "_";
    loop2->u.for_in_dict.val_name = "v";
    loop2->u.for_in_dict.dict_expr = ex_var("d", dict_sa_ty);
    loop2->u.for_in_dict.body = st_if(ex_cast_is(ex_var("v", any_ty), cg_ty_string()),
                                      st_comp("str_cnt", CG_OP_ADD, ex_int(1)),
                                      NULL);

    CgStmt *loop3 = st_alloc(CG_STMT_FOR_IN_DICT);
    loop3->u.for_in_dict.key_name = "k";
    loop3->u.for_in_dict.val_name = "_";
    loop3->u.for_in_dict.dict_expr = ex_var("d", dict_sa_ty);
    loop3->u.for_in_dict.body = st_comp("key_cnt", CG_OP_ADD, ex_int(1));

    CgExpr *ik[2] = { ex_int(1), ex_int(2) };
    CgExpr *iv[2] = { ex_str("int_key_heap_string_00001"), ex_int(250) };
    CgExpr *iget1 = ex_alloc(CG_EXPR_DICT_GET, opt_any_ty);
    iget1->u.dict_get.dict = ex_var("di", dict_ia_ty);
    iget1->u.dict_get.key = ex_int(2);

    CgExpr *bp_s = ex_alloc(CG_EXPR_FIELD, cg_ty_string());
    bp_s->u.field.base = ex_var("bp", big_ty);
    bp_s->u.field.field_name = "s";

    CgStmt *stmts[] = {
        st_var("empty", dict_sa_ty, empty_lit, false),
        st_expr(ex_print2(empty_cnt, empty_is)),
        st_var("d", dict_sa_ty, ex_dict_lit(dict_sa_ty, keys, vals, 4), true),
        st_expr(ex_print2(d_cnt, d_is)),
        st_if_let("va", get_a,
                  st_expr(ex_print1(ex_coalesce(ex_cast_opt(ex_var("va", any_ty), cg_ty_int(), opt_int_ty), ex_int(-1)))),
                  st_expr(ex_print1(ex_int(-2)))),
        st_if_let("vb", get_b,
                  st_expr(ex_print1(ex_coalesce(ex_cast_opt(ex_var("vb", any_ty), cg_ty_string(), opt_str_ty), ex_str("bad")))),
                  st_expr(ex_print1(ex_str("nil")))),
        st_if_let("vbig", get_big,
                  st_if_let("bp", ex_cast_opt(ex_var("vbig", any_ty), big_ty, opt_big_ty),
                            st_expr(ex_print1(bp_s)),
                            st_expr(ex_print1(ex_str("cast_fail")))),
                  st_expr(ex_print1(ex_str("nil")))),
        st_if_let("vm", get_miss,
                  st_expr(ex_print1(ex_str("hit"))),
                  st_expr(ex_print1(ex_str("miss")))),
        set_e,
        set_a,
        rem_b,
        st_var("oa", opt_any_ty, get_a2, false),
        st_if_let("oa1", ex_var("oa", opt_any_ty),
                  st_expr(ex_print1(ex_coalesce(ex_cast_opt(ex_var("oa1", any_ty), cg_ty_string(), opt_str_ty), ex_str("bad")))),
                  st_expr(ex_print1(ex_str("nil")))),
        st_if_let("oa2", ex_var("oa", opt_any_ty),
                  st_expr(ex_print1(ex_coalesce(ex_cast_opt(ex_var("oa2", any_ty), cg_ty_string(), opt_str_ty), ex_str("bad")))),
                  st_expr(ex_print1(ex_str("nil")))),
        st_var("seen", cg_ty_int(), ex_int(0), true),
        st_var("int_sum", cg_ty_int(), ex_int(0), true),
        loop1,
        st_expr(ex_print2(ex_var("seen", cg_ty_int()), ex_var("int_sum", cg_ty_int()))),
        st_var("str_cnt", cg_ty_int(), ex_int(0), true),
        loop2,
        st_expr(ex_print1(ex_var("str_cnt", cg_ty_int()))),
        st_var("key_cnt", cg_ty_int(), ex_int(0), true),
        loop3,
        st_expr(ex_print1(ex_var("key_cnt", cg_ty_int()))),
        st_var("di", dict_ia_ty, ex_dict_lit(dict_ia_ty, ik, iv, 2), false),
        st_if_let("iv2", iget1,
                  st_expr(ex_print1(ex_coalesce(ex_cast_opt(ex_var("iv2", any_ty), cg_ty_int(), opt_int_ty), ex_int(-1)))),
                  st_expr(ex_print1(ex_int(-2)))),
    };

    assert(cg_fn_emit_script_main(&mod, st_block(stmts, (int)(sizeof(stmts) / sizeof(stmts[0])))));
    const char *obj = "/tmp/w17c_dict_any.o";
    assert(cg_mod_write_obj(&mod, obj, CG_PLAT_MACOS));
    cg_mod_free(&mod);

    const char *swift_ref =
        "struct BigPayload { var a: Int; var b: Int; var c: Int; var s: String }\n"
        "let empty: [String: Any] = [:]\n"
        "print(empty.count, empty.isEmpty)\n"
        "var d: [String: Any] = [\"a\": 42, \"b\": \"heap_value_string_00001\", \"c\": 3.5, \"big\": BigPayload(a: 1, b: 2, c: 3, s: \"heap_boxed_big_struct_001\")]\n"
        "print(d.count, d.isEmpty)\n"
        "print((d[\"a\"] as? Int) ?? -1)\n"
        "print((d[\"b\"] as? String) ?? \"bad\")\n"
        "print((d[\"big\"] as? BigPayload)?.s ?? \"cast_fail\")\n"
        "print(d[\"missing\"] == nil ? \"miss\" : \"hit\")\n"
        "d[\"e\"] = 100\n"
        "d[\"a\"] = \"replaced_heap_string_0002\"\n"
        "d[\"b\"] = nil\n"
        "let oa: Any? = d[\"a\"]\n"
        "print((oa as? String) ?? \"bad\")\n"
        "print((oa as? String) ?? \"bad\")\n"
        "var seen = 0\n"
        "var intSum = 0\n"
        "for (_, v) in d {\n"
        "    seen += 1\n"
        "    if let iv = v as? Int { intSum += iv }\n"
        "}\n"
        "print(seen, intSum)\n"
        "var strCnt = 0\n"
        "for (_, v) in d {\n"
        "    if v is String { strCnt += 1 }\n"
        "}\n"
        "print(strCnt)\n"
        "var keyCnt = 0\n"
        "for (_, _) in d { keyCnt += 1 }\n"
        "print(keyCnt)\n"
        "let di: [Int: Any] = [1: \"int_key_heap_string_00001\", 2: 250]\n"
        "print((di[2] as? Int) ?? -1)\n";

    const char *expected =
        "0 true\n"
        "4 false\n"
        "42\n"
        "heap_value_string_00001\n"
        "heap_boxed_big_struct_001\n"
        "miss\n"
        "replaced_heap_string_0002\n"
        "replaced_heap_string_0002\n"
        "4 100\n"
        "1\n"
        "4\n"
        "250\n";

    link_compare_and_leakcheck("dict_any_ops", obj, swift_ref, expected);
}

/* ---- Test 3: Array stdlib methods (first, last, contains, removeAll) ---- */
static void test_array_stdlib_ops(void) {
    CgModule mod;
    cg_mod_init(&mod, "W17CArr");
    cg_fn_clear_ext_registry(&mod);

    CgType ia = cg_ty_array(cg_ty_int());
    CgType sa = cg_ty_array(cg_ty_string());
    CgType da = cg_ty_array(cg_ty_double());
    CgType ba = cg_ty_array(cg_ty_bool());
    CgType opt_i = cg_ty_optional(cg_ty_int());
    CgType opt_s = cg_ty_optional(cg_ty_string());

    CgExpr *nums_e[3] = { ex_int(10), ex_int(20), ex_int(30) };
    CgExpr *words_e[3] = {
        ex_str("alpha_heap_element_000001"),
        ex_str("beta_heap_element_0000002"),
        ex_str("gamma_heap_element_000003"),
    };
    CgExpr *dbls_e[2] = { ex_dbl(1.5), ex_dbl(2.5) };
    CgExpr *bools_e[2] = { ex_bool(false), ex_bool(true) };

    CgExpr *n_first = ex_alloc(CG_EXPR_ARRAY_FIRST, opt_i); n_first->u.array_operand = ex_var("nums", ia);
    CgExpr *n_last  = ex_alloc(CG_EXPR_ARRAY_LAST,  opt_i); n_last->u.array_operand  = ex_var("nums", ia);
    CgExpr *e_first = ex_alloc(CG_EXPR_ARRAY_FIRST, opt_i); e_first->u.array_operand = ex_var("empty", ia);
    CgExpr *e_last  = ex_alloc(CG_EXPR_ARRAY_LAST,  opt_i); e_last->u.array_operand  = ex_var("empty", ia);
    CgExpr *n_c20   = ex_alloc(CG_EXPR_ARRAY_CONTAINS, cg_ty_bool());
    n_c20->u.array_contains.array = ex_var("nums", ia); n_c20->u.array_contains.elem = ex_int(20);
    CgExpr *n_c99   = ex_alloc(CG_EXPR_ARRAY_CONTAINS, cg_ty_bool());
    n_c99->u.array_contains.array = ex_var("nums", ia); n_c99->u.array_contains.elem = ex_int(99);

    CgStmt *n_rem = st_alloc(CG_STMT_ARRAY_REMOVE_ALL);
    n_rem->u.array_remove_all.var_name = "nums";
    CgExpr *n_cnt = ex_alloc(CG_EXPR_ARRAY_COUNT, cg_ty_int()); n_cnt->u.array_operand = ex_var("nums", ia);
    CgExpr *n_first2 = ex_alloc(CG_EXPR_ARRAY_FIRST, opt_i); n_first2->u.array_operand = ex_var("nums", ia);

    CgExpr *w_first = ex_alloc(CG_EXPR_ARRAY_FIRST, opt_s); w_first->u.array_operand = ex_var("words", sa);
    CgExpr *w_last  = ex_alloc(CG_EXPR_ARRAY_LAST,  opt_s); w_last->u.array_operand  = ex_var("words", sa);
    CgExpr *w_c1 = ex_alloc(CG_EXPR_ARRAY_CONTAINS, cg_ty_bool());
    w_c1->u.array_contains.array = ex_var("words", sa); w_c1->u.array_contains.elem = ex_str("beta_heap_element_0000002");
    CgExpr *w_c2 = ex_alloc(CG_EXPR_ARRAY_CONTAINS, cg_ty_bool());
    w_c2->u.array_contains.array = ex_var("words", sa); w_c2->u.array_contains.elem = ex_str("delta_heap_element_000004");
    CgStmt *w_rem = st_alloc(CG_STMT_ARRAY_REMOVE_ALL);
    w_rem->u.array_remove_all.var_name = "words";
    w_rem->u.array_remove_all.keeping_capacity = ex_bool(true);
    CgExpr *w_cnt = ex_alloc(CG_EXPR_ARRAY_COUNT, cg_ty_int()); w_cnt->u.array_operand = ex_var("words", sa);
    CgExpr *w_c3 = ex_alloc(CG_EXPR_ARRAY_CONTAINS, cg_ty_bool());
    w_c3->u.array_contains.array = ex_var("words", sa); w_c3->u.array_contains.elem = ex_str("alpha_heap_element_000001");

    CgExpr *d_c = ex_alloc(CG_EXPR_ARRAY_CONTAINS, cg_ty_bool());
    d_c->u.array_contains.array = ex_var("dbls", da); d_c->u.array_contains.elem = ex_dbl(2.5);
    CgExpr *b_c = ex_alloc(CG_EXPR_ARRAY_CONTAINS, cg_ty_bool());
    b_c->u.array_contains.array = ex_var("bools", ba); b_c->u.array_contains.elem = ex_bool(true);

    CgStmt *stmts[] = {
        st_var("nums", ia, ex_array_lit(ia, nums_e, 3), true),
        st_var("empty", ia, ex_array_lit(ia, NULL, 0), false),
        st_expr(ex_print2(ex_coalesce(n_first, ex_int(-1)), ex_coalesce(n_last, ex_int(-1)))),
        st_expr(ex_print2(ex_coalesce(e_first, ex_int(-1)), ex_coalesce(e_last, ex_int(-1)))),
        st_expr(ex_print2(n_c20, n_c99)),
        n_rem,
        st_expr(ex_print2(n_cnt, ex_coalesce(n_first2, ex_int(-1)))),
        st_var("words", sa, ex_array_lit(sa, words_e, 3), true),
        st_expr(ex_print2(ex_coalesce(w_first, ex_str("none")), ex_coalesce(w_last, ex_str("none")))),
        st_expr(ex_print2(w_c1, w_c2)),
        w_rem,
        st_expr(ex_print2(w_cnt, w_c3)),
        st_var("dbls", da, ex_array_lit(da, dbls_e, 2), false),
        st_var("bools", ba, ex_array_lit(ba, bools_e, 2), false),
        st_expr(ex_print2(d_c, b_c)),
    };

    assert(cg_fn_emit_script_main(&mod, st_block(stmts, (int)(sizeof(stmts) / sizeof(stmts[0])))));
    const char *obj = "/tmp/w17c_array_stdlib.o";
    assert(cg_mod_write_obj(&mod, obj, CG_PLAT_MACOS));
    cg_mod_free(&mod);

    const char *swift_ref =
        "var nums = [10, 20, 30]\n"
        "let empty: [Int] = []\n"
        "print(nums.first ?? -1, nums.last ?? -1)\n"
        "print(empty.first ?? -1, empty.last ?? -1)\n"
        "print(nums.contains(20), nums.contains(99))\n"
        "nums.removeAll()\n"
        "print(nums.count, nums.first ?? -1)\n"
        "var words = [\"alpha_heap_element_000001\", \"beta_heap_element_0000002\", \"gamma_heap_element_000003\"]\n"
        "print(words.first ?? \"none\", words.last ?? \"none\")\n"
        "print(words.contains(\"beta_heap_element_0000002\"), words.contains(\"delta_heap_element_000004\"))\n"
        "words.removeAll(keepingCapacity: true)\n"
        "print(words.count, words.contains(\"alpha_heap_element_000001\"))\n"
        "let dbls = [1.5, 2.5]\n"
        "let bools = [false, true]\n"
        "print(dbls.contains(2.5), bools.contains(true))\n";

    const char *expected =
        "10 30\n"
        "-1 -1\n"
        "true false\n"
        "0 -1\n"
        "alpha_heap_element_000001 gamma_heap_element_000003\n"
        "true false\n"
        "0 false\n"
        "true true\n";

    link_compare_and_leakcheck("array_stdlib_ops", obj, swift_ref, expected);
}

/* ---- Test 4: String stdlib methods + Int(str) ---- */
static void test_string_stdlib_ops(void) {
    CgModule mod;
    cg_mod_init(&mod, "W17CStr");
    cg_fn_clear_ext_registry(&mod);

    CgType st = cg_ty_string();
    CgType oi = cg_ty_optional(cg_ty_int());

    CgExpr *e1 = ex_alloc(CG_EXPR_STR_IS_EMPTY, cg_ty_bool()); e1->u.str_operand = ex_str("");
    CgExpr *e2 = ex_alloc(CG_EXPR_STR_IS_EMPTY, cg_ty_bool()); e2->u.str_operand = ex_var("s", st);
    CgExpr *lo = ex_alloc(CG_EXPR_STR_LOWERCASED, st); lo->u.str_operand = ex_var("s", st);
    CgExpr *up = ex_alloc(CG_EXPR_STR_UPPERCASED, st); up->u.str_operand = ex_var("s", st);
    CgExpr *lo_empty = ex_alloc(CG_EXPR_STR_LOWERCASED, st); lo_empty->u.str_operand = ex_str("");

    CgExpr *hp1 = ex_alloc(CG_EXPR_STR_HAS_PREFIX, cg_ty_bool());
    hp1->u.str_binop.str = ex_var("s", st); hp1->u.str_binop.arg = ex_str("Hello");
    CgExpr *hp2 = ex_alloc(CG_EXPR_STR_HAS_PREFIX, cg_ty_bool());
    hp2->u.str_binop.str = ex_var("s", st); hp2->u.str_binop.arg = ex_str("hello");

    CgExpr *hs1 = ex_alloc(CG_EXPR_STR_HAS_SUFFIX, cg_ty_bool());
    hs1->u.str_binop.str = ex_var("s", st); hs1->u.str_binop.arg = ex_str("WORLD_9876543210!");
    CgExpr *hs2 = ex_alloc(CG_EXPR_STR_HAS_SUFFIX, cg_ty_bool());
    hs2->u.str_binop.str = ex_var("s", st); hs2->u.str_binop.arg = ex_str("nope");

    CgExpr *sc1 = ex_alloc(CG_EXPR_STR_CONTAINS, cg_ty_bool());
    sc1->u.str_binop.str = ex_var("s", st); sc1->u.str_binop.arg = ex_str("WORLD");
    CgExpr *sc2 = ex_alloc(CG_EXPR_STR_CONTAINS, cg_ty_bool());
    sc2->u.str_binop.str = ex_var("s", st); sc2->u.str_binop.arg = ex_str("zzzz");
    CgExpr *sc3 = ex_alloc(CG_EXPR_STR_CONTAINS, cg_ty_bool());
    sc3->u.str_binop.str = ex_var("s", st); sc3->u.str_binop.arg = ex_str("");

    CgExpr *i1 = ex_alloc(CG_EXPR_INT_FROM_STR, oi); i1->u.str_operand = ex_str("42");
    CgExpr *i2 = ex_alloc(CG_EXPR_INT_FROM_STR, oi); i2->u.str_operand = ex_str("-17");
    CgExpr *i3 = ex_alloc(CG_EXPR_INT_FROM_STR, oi); i3->u.str_operand = ex_str("0");
    CgExpr *i4 = ex_alloc(CG_EXPR_INT_FROM_STR, oi); i4->u.str_operand = ex_str("not_a_number_heap_string_01");
    CgExpr *i5 = ex_alloc(CG_EXPR_INT_FROM_STR, oi); i5->u.str_operand = ex_str("");

    CgStmt *stmts[] = {
        st_var("s", st, ex_str("Hello Mixed WORLD_9876543210!"), false),
        st_expr(ex_print2(e1, e2)),
        st_expr(ex_print1(lo)),
        st_expr(ex_print1(up)),
        st_expr(ex_print1(lo_empty)),
        st_expr(ex_print2(hp1, hp2)),
        st_expr(ex_print2(hs1, hs2)),
        st_expr(ex_print2(sc1, sc2)),
        st_expr(ex_print1(sc3)),
        st_expr(ex_print2(ex_coalesce(i1, ex_int(-999)), ex_coalesce(i2, ex_int(-999)))),
        st_expr(ex_print2(ex_coalesce(i3, ex_int(-999)), ex_coalesce(i4, ex_int(-999)))),
        st_expr(ex_print1(ex_coalesce(i5, ex_int(-999)))),
    };

    assert(cg_fn_emit_script_main(&mod, st_block(stmts, (int)(sizeof(stmts) / sizeof(stmts[0])))));
    const char *obj = "/tmp/w17c_string_stdlib.o";
    assert(cg_mod_write_obj(&mod, obj, CG_PLAT_MACOS));
    cg_mod_free(&mod);

    const char *swift_ref =
        "import Foundation\n"
        "let s = \"Hello Mixed WORLD_9876543210!\"\n"
        "print(\"\".isEmpty, s.isEmpty)\n"
        "print(s.lowercased())\n"
        "print(s.uppercased())\n"
        "print(\"\".lowercased())\n"
        "print(s.hasPrefix(\"Hello\"), s.hasPrefix(\"hello\"))\n"
        "print(s.hasSuffix(\"WORLD_9876543210!\"), s.hasSuffix(\"nope\"))\n"
        "print(s.contains(\"WORLD\"), s.contains(\"zzzz\"))\n"
        "print(s.contains(\"\"))\n"
        "print(Int(\"42\") ?? -999, Int(\"-17\") ?? -999)\n"
        "print(Int(\"0\") ?? -999, Int(\"not_a_number_heap_string_01\") ?? -999)\n"
        "print(Int(\"\") ?? -999)\n";

    const char *expected =
        "true false\n"
        "hello mixed world_9876543210!\n"
        "HELLO MIXED WORLD_9876543210!\n"
        "\n"
        "true false\n"
        "true false\n"
        "true false\n"
        "false\n"
        "42 -17\n"
        "0 -999\n"
        "-999\n";

    link_compare_and_leakcheck("string_stdlib_ops", obj, swift_ref, expected);
}

int main(void) {
    test_class_deinit_nonempty();
    test_dict_any_ops();
    test_array_stdlib_ops();
    test_string_stdlib_ops();
    printf("\n=== test_wave17c: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
