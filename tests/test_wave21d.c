/*
 * test_wave21d.c — Verification suite for Wave-21D:
 *   1. Fixed-width integer types (Int8/16/32/64, UInt/8/16/32/64), arithmetic,
 *      signed vs unsigned comparisons, struct layout & Swift 6.4.4 ABI round-trip.
 *   2. [UInt8] array ops & single-payload enum with [UInt8] payload layout.
 *   3. @MainActor @Sendable / async throws / Optional closure typecheck layout,
 *      thick function pointer (16B/8A), and nil extra inhabitant (fn_ptr == 0)
 *      parity against swiftc 6.4.4.
 *   4. RMOD2 export/import round-trip preserving fixed-width ints, closures,
 *      nested types, static let members, and typealiases (0 leaks).
 */
#include "../src/codegen_fn.h"
#include "../src/lexer.h"
#include "../src/parser.h"
#include "../src/typecheck.h"
#include "../sdk/rapidmod.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_pass = 0;
static int g_fail = 0;

static void check(bool cond, const char *name, const char *detail) {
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

static SourceFile *parse_str(const char *src, Arena *arena) {
    ParseResult pr;
    memset(&pr, 0, sizeof(pr));
    SourceFile *sf = parse_source_file(arena, src, (uint32_t)strlen(src), &pr);
    assert(sf != NULL && pr.ok);
    return sf;
}

/* ---- 1. Typecheck fixed-width ints, literal coercions, closures & mangling ---- */
static void test_typecheck_fixed_ints_and_closures(void) {
    const char *src =
        "struct BytePacket {\n"
        "    let version: UInt8\n"
        "    let flags: UInt16\n"
        "    let code: Int32\n"
        "    let raw: UInt64\n"
        "    let delta: Int8\n"
        "    let short: Int16\n"
        "    let wide: Int64\n"
        "    let count: UInt\n"
        "    let scalar: Unicode.Scalar\n"
        "    let tag: StaticString\n"
        "    let bytes: [UInt8]\n"
        "    var maxByte: UInt8 { 255 }\n"
        "    var maxU64: UInt64 { 0x3fff_ffff_ffff_ffff }\n"
        "    var minI8: Int8 { -128 }\n"
        "    let onEvent: @MainActor @Sendable (UInt8) -> Void\n"
        "    let onAsync: (@Sendable () async throws -> Int)?\n"
        "    let onSimple: (() -> Void)?\n"
        "}\n"
        "let g_u8: UInt8 = 3\n"
        "let g_i8: Int8 = -128\n"
        "let g_u64: UInt64 = 0x3fff_ffff_ffff_ffff\n"
        "let g_bytes: [UInt8] = [0, 1, 255]\n"
        "let g_opt_cb: (@MainActor @Sendable (Int) -> Void)? = nil\n";

    Arena arena;
    arena_init(&arena, 65536);
    SourceFile *sf = parse_str(src, &arena);

    TcOptions opts;
    memset(&opts, 0, sizeof(opts));
    TcContext *tc = tc_create(&opts);
    TcResult res;
    memset(&res, 0, sizeof(res));
    bool ok = tc_check_file(tc, sf, &res);
    if (!ok) tc_print_diags(tc, stderr);
    check(ok && res.error_count == 0, "tc_fixed_ints_and_closures", "unexpected type errors");

    /* Verify exact Swift 6.4.4 layouts via tc_type_layout_from_name */
    TcTypeLayout lo;
    bool l_ok = true;
    l_ok = l_ok && tc_type_layout_from_name(tc, "Int8", &lo) && lo.size == 1 && lo.align == 1 && lo.stride == 1;
    l_ok = l_ok && tc_type_layout_from_name(tc, "UInt8", &lo) && lo.size == 1 && lo.align == 1 && lo.stride == 1;
    l_ok = l_ok && tc_type_layout_from_name(tc, "Int16", &lo) && lo.size == 2 && lo.align == 2 && lo.stride == 2;
    l_ok = l_ok && tc_type_layout_from_name(tc, "UInt16", &lo) && lo.size == 2 && lo.align == 2 && lo.stride == 2;
    l_ok = l_ok && tc_type_layout_from_name(tc, "Int32", &lo) && lo.size == 4 && lo.align == 4 && lo.stride == 4;
    l_ok = l_ok && tc_type_layout_from_name(tc, "UInt32", &lo) && lo.size == 4 && lo.align == 4 && lo.stride == 4;
    l_ok = l_ok && tc_type_layout_from_name(tc, "Int64", &lo) && lo.size == 8 && lo.align == 8 && lo.stride == 8;
    l_ok = l_ok && tc_type_layout_from_name(tc, "UInt64", &lo) && lo.size == 8 && lo.align == 8 && lo.stride == 8;
    l_ok = l_ok && tc_type_layout_from_name(tc, "UInt", &lo) && lo.size == 8 && lo.align == 8 && lo.stride == 8;
    l_ok = l_ok && tc_type_layout_from_name(tc, "Unicode.Scalar", &lo) && lo.size == 4 && lo.align == 4 && lo.stride == 4;
    l_ok = l_ok && tc_type_layout_from_name(tc, "StaticString", &lo) && lo.size == 17 && lo.align == 8 && lo.stride == 24;
    l_ok = l_ok && tc_type_layout_from_name(tc, "[UInt8]", &lo) && lo.size == 8 && lo.align == 8 && lo.is_nontrivial;
    l_ok = l_ok && tc_type_layout_from_name(tc, "UInt8?", &lo) && lo.size == 2 && lo.align == 1 && lo.stride == 2;
    l_ok = l_ok && tc_type_layout_from_name(tc, "UInt16?", &lo) && lo.size == 3 && lo.align == 2 && lo.stride == 4;
    l_ok = l_ok && tc_type_layout_from_name(tc, "UInt32?", &lo) && lo.size == 5 && lo.align == 4 && lo.stride == 8;
    l_ok = l_ok && tc_type_layout_from_name(tc, "UInt64?", &lo) && lo.size == 9 && lo.align == 8 && lo.stride == 16;
    l_ok = l_ok && tc_type_layout_from_name(tc, "StaticString?", &lo) && lo.size == 18 && lo.align == 8 && lo.stride == 24;
    check(l_ok, "tc_layouts_fixed_ints_and_optionals", "layout mismatch vs Swift 6.4.4");

    bool cl_ok = true;
    cl_ok = cl_ok && tc_type_layout_from_name(tc, "@MainActor @Sendable (Int) -> Void", &lo)
            && lo.size == 16 && lo.align == 8 && lo.stride == 16 && lo.is_nontrivial
            && lo.is_closure && lo.is_main_actor && lo.is_sendable;
    cl_ok = cl_ok && tc_type_layout_from_name(tc, "(@Sendable () async throws -> Int)?", &lo)
            && lo.size == 16 && lo.align == 8 && lo.stride == 16 && lo.is_nontrivial
            && lo.is_optional_closure && lo.is_sendable && lo.is_async && lo.is_throws
            && lo.xi_count == 0x7FFFFFFEu;
    cl_ok = cl_ok && tc_type_layout_from_name(tc, "(() -> Void)?", &lo)
            && lo.size == 16 && lo.align == 8 && lo.stride == 16 && lo.is_optional_closure;
    check(cl_ok, "tc_layouts_attributed_and_optional_closures", "closure layout mismatch");

    /* Verify stdlib mangling matches swiftc 6.4.4 */
    TcType *t_u8 = tc_lookup_global_type(tc, "g_u8");
    TcType *t_bytes = tc_lookup_global_type(tc, "g_bytes");
    TcType *t_opt_cb = tc_lookup_global_type(tc, "g_opt_cb");
    char m1[64] = {0}, m2[64] = {0}, m3[64] = {0};
    bool mg_ok = tc_type_mangle_stdlib(t_u8, m1, sizeof(m1)) && strcmp(m1, "s5UInt8V") == 0
              && tc_type_mangle_stdlib(t_bytes, m2, sizeof(m2)) && strcmp(m2, "Says5UInt8VG") == 0
              && tc_type_mangle_stdlib(t_opt_cb, m3, sizeof(m3)) && strcmp(m3, "ySiYbScMYccSg") == 0;
    if (!mg_ok) fprintf(stderr, "mangle got: u8=%s bytes=%s opt_cb=%s\n", m1, m2, m3);
    check(mg_ok, "tc_stdlib_mangling_parity", "mangling mismatch");

    /* Verify literal overflow rejected cleanly for fixed-width ints */
    tc_destroy(tc);
    arena_free(&arena);

    const char *bad_src = "let bad: UInt8 = 256\nlet bad2: Int8 = 128\n";
    Arena a2;
    arena_init(&a2, 65536);
    SourceFile *sf2 = parse_str(bad_src, &a2);
    TcContext *tc2 = tc_create(&opts);
    TcResult r2;
    memset(&r2, 0, sizeof(r2));
    bool ok2 = tc_check_file(tc2, sf2, &r2);
    check(!ok2 && r2.error_count >= 2, "tc_fixed_int_literal_bounds", "expected overflow errors");
    tc_destroy(tc2);
    arena_free(&a2);
}

/* ---- 2. Codegen fixed-width int arithmetic, signed vs unsigned cmp, [UInt8], Optional<Closure> ---- */
static void test_codegen_abi_and_swiftc_parity(void) {
    CgModule mod;
    cg_mod_init(&mod, "W21DMod");
    cg_mod_ensure_header(&mod);

    /* Verify codegen type layouts match Swift 6.4.4 */
    CgType t_i8  = cg_ty_int8();
    CgType t_i16 = cg_ty_int16();
    CgType t_i32 = cg_ty_int32();
    CgType t_i64 = cg_ty_int64();
    CgType t_u   = cg_ty_uint();
    CgType t_u8  = cg_ty_uint8();
    CgType t_u16 = cg_ty_uint16();
    CgType t_u32 = cg_ty_uint32();
    CgType t_u64 = cg_ty_uint64();
    CgType t_us  = cg_ty_unicode_scalar();
    CgType t_ss  = cg_ty_static_string();
    CgType t_arr_u8 = cg_ty_array(t_u8);
    CgType t_cls_p[1] = { t_u8 };
    CgType t_cls = cg_ty_closure_ex(cg_ty_void(), t_cls_p, 1, false, true, true, false, false);
    CgType t_opt_cls = cg_ty_optional_closure(&mod, t_cls);
    CgType t_opt_u8 = cg_ty_optional_value(&mod, t_u8);

    bool cg_lo_ok = (t_i8.size == 1 && t_i16.size == 2 && t_i32.size == 4 && t_i64.size == 8)
                 && (t_u.size == 8 && t_u8.size == 1 && t_u16.size == 2 && t_u32.size == 4 && t_u64.size == 8)
                 && (t_us.size == 4 && t_us.align == 4)
                 && (t_ss.size == 17 && t_ss.align == 8 && t_ss.stride == 24)
                 && (t_arr_u8.size == 8 && t_arr_u8.is_nontrivial)
                 && (t_cls.size == 16 && t_cls.align == 8 && t_cls.is_nontrivial)
                 && (t_opt_cls.size == 16 && t_opt_cls.align == 8 && t_opt_cls.stride == 16 && cg_ty_opt_is_closure(&mod, t_opt_cls))
                 && (t_opt_u8.size == 2 && t_opt_u8.align == 1 && t_opt_u8.stride == 2);
    check(cg_lo_ok, "cg_fixed_int_and_opt_closure_layouts", "codegen layout mismatch");

    /* Single-payload enum with [UInt8] payload */
    CgEnumDesc ev;
    memset(&ev, 0, sizeof(ev));
    ev.name = "ByteBuf";
    ev.ncases = 2;
    ev.cases[0].name = "bytes"; ev.cases[0].has_payload = true; ev.cases[0].payload_ty = t_arr_u8;
    ev.cases[1].name = "empty"; ev.cases[1].has_payload = false;
    int eidx = cg_mod_add_enum(&mod, &ev);
    check(eidx >= 0 && mod.enums[eidx].size == 8 && mod.enums[eidx].align == 8,
          "cg_enum_uint8_array_payload_layout", "expected 8B/8A single-payload enum");

    /* Function 1: u8_gt(a: UInt8, b: UInt8) -> Bool  (unsigned: 250 > 5 == true!) */
    CgExpr ea1 = { .kind = CG_EXPR_VAR, .type = t_u8, .u.var_name = "a" };
    CgExpr eb1 = { .kind = CG_EXPR_VAR, .type = t_u8, .u.var_name = "b" };
    CgExpr egt1 = { .kind = CG_EXPR_BINOP, .type = cg_ty_bool(), .u.binop = { CG_OP_GT, &ea1, &eb1 } };
    CgStmt sr1 = { .kind = CG_STMT_RETURN, .u.ret_expr = &egt1 };
    CgFuncDesc f1;
    memset(&f1, 0, sizeof(f1));
    f1.name = "u8_gt"; f1.owner_struct_idx = -1; f1.is_public = true;
    f1.nparams = 2;
    f1.params[0].name = "a"; f1.params[0].type = t_u8;
    f1.params[1].name = "b"; f1.params[1].type = t_u8;
    f1.ret_ty = cg_ty_bool();
    f1.body = &sr1;
    check(cg_emit_func(&mod, &f1), "cg_emit_u8_gt", "emit failed");

    /* Function 2: i8_lt(a: Int8, b: Int8) -> Bool (signed: -5 < 5 == true!) */
    CgExpr ea2 = { .kind = CG_EXPR_VAR, .type = t_i8, .u.var_name = "a" };
    CgExpr eb2 = { .kind = CG_EXPR_VAR, .type = t_i8, .u.var_name = "b" };
    CgExpr elt2 = { .kind = CG_EXPR_BINOP, .type = cg_ty_bool(), .u.binop = { CG_OP_LT, &ea2, &eb2 } };
    CgStmt sr2 = { .kind = CG_STMT_RETURN, .u.ret_expr = &elt2 };
    CgFuncDesc f2;
    memset(&f2, 0, sizeof(f2));
    f2.name = "i8_lt"; f2.owner_struct_idx = -1; f2.is_public = true;
    f2.nparams = 2;
    f2.params[0].name = "a"; f2.params[0].type = t_i8;
    f2.params[1].name = "b"; f2.params[1].type = t_i8;
    f2.ret_ty = cg_ty_bool();
    f2.body = &sr2;
    check(cg_emit_func(&mod, &f2), "cg_emit_i8_lt", "emit failed");

    /* Function 3: u8_add_wrap(a: UInt8, b: UInt8) -> UInt8 (250 &+ 10 == 4) */
    CgExpr ea3 = { .kind = CG_EXPR_VAR, .type = t_u8, .u.var_name = "a" };
    CgExpr eb3 = { .kind = CG_EXPR_VAR, .type = t_u8, .u.var_name = "b" };
    CgExpr eadd3 = { .kind = CG_EXPR_BINOP, .type = t_u8, .u.binop = { CG_OP_WRAP_ADD, &ea3, &eb3 } };
    CgStmt sr3 = { .kind = CG_STMT_RETURN, .u.ret_expr = &eadd3 };
    CgFuncDesc f3;
    memset(&f3, 0, sizeof(f3));
    f3.name = "u8_add_wrap"; f3.owner_struct_idx = -1; f3.is_public = true;
    f3.nparams = 2;
    f3.params[0].name = "a"; f3.params[0].type = t_u8;
    f3.params[1].name = "b"; f3.params[1].type = t_u8;
    f3.ret_ty = t_u8;
    f3.body = &sr3;
    check(cg_emit_func(&mod, &f3), "cg_emit_u8_add_wrap", "emit failed");

    /* Function 4: opt_cl_is_nil(cb: (() -> Void)?) -> Bool (fn_ptr == 0 extra inhabitant) */
    CgType t_void_cls = cg_ty_closure(cg_ty_void(), NULL, 0);
    CgType t_opt_void_cls = cg_ty_optional_closure(&mod, t_void_cls);
    CgExpr ecb = { .kind = CG_EXPR_VAR, .type = t_opt_void_cls, .u.var_name = "cb" };
    CgExpr etrue = { .kind = CG_EXPR_BOOL_LIT, .type = cg_ty_bool(), .u.bool_val = true };
    CgExpr efalse = { .kind = CG_EXPR_BOOL_LIT, .type = cg_ty_bool(), .u.bool_val = false };
    CgStmt st_then = { .kind = CG_STMT_RETURN, .u.ret_expr = &efalse };
    CgStmt st_else = { .kind = CG_STMT_RETURN, .u.ret_expr = &etrue };
    CgStmt st_if = { .kind = CG_STMT_IF_LET, .u.if_let = { "fn", &ecb, &st_then, &st_else } };
    CgFuncDesc f4;
    memset(&f4, 0, sizeof(f4));
    f4.name = "opt_cl_is_nil"; f4.owner_struct_idx = -1; f4.is_public = true;
    f4.nparams = 1;
    f4.params[0].name = "cb"; f4.params[0].type = t_opt_void_cls;
    f4.ret_ty = cg_ty_bool();
    f4.body = &st_if;
    check(cg_emit_func(&mod, &f4), "cg_emit_opt_cl_is_nil", "emit failed");

    /* Function 5: make_bytes() -> [UInt8] ([10, 20, 250]) */
    CgExpr b0 = { .kind = CG_EXPR_INT_LIT, .type = t_u8, .u.int_val = 10 };
    CgExpr b1 = { .kind = CG_EXPR_INT_LIT, .type = t_u8, .u.int_val = 20 };
    CgExpr b2 = { .kind = CG_EXPR_INT_LIT, .type = t_u8, .u.int_val = 250 };
    CgExpr *belems[3] = { &b0, &b1, &b2 };
    CgExpr elit = { .kind = CG_EXPR_ARRAY_LIT, .type = t_arr_u8, .u.array_lit = { belems, 3 } };
    CgStmt sr5 = { .kind = CG_STMT_RETURN, .u.ret_expr = &elit };
    CgFuncDesc f5;
    memset(&f5, 0, sizeof(f5));
    f5.name = "make_bytes"; f5.owner_struct_idx = -1; f5.is_public = true;
    f5.nparams = 0; f5.ret_ty = t_arr_u8; f5.body = &sr5;
    check(cg_emit_func(&mod, &f5), "cg_emit_make_bytes", "emit failed");

    /* Write object file and link against a real swiftc 6.4.4 caller! */
    const char *obj = "/tmp/w21d_mod.o";
    const char *caller = "/tmp/w21d_caller.swift";
    const char *exe = "/tmp/w21d_exe";
    unlink(obj); unlink(caller); unlink(exe);
    bool w_ok = cg_mod_write_obj(&mod, obj, CG_PLAT_MACOS);
    cg_fn_clear_ext_registry(&mod);
    cg_mod_free(&mod);
    check(w_ok, "cg_write_obj", "failed to write Mach-O object");
    if (!w_ok) return;

    write_text(caller,
        "@_silgen_name(\"$s7W21DMod5u8_gtySbs5UInt8V_ADtF\")\n"
        "func u8_gt(_ a: UInt8, _ b: UInt8) -> Bool\n"
        "@_silgen_name(\"$s7W21DMod5i8_ltySbs4Int8V_ADtF\")\n"
        "func i8_lt(_ a: Int8, _ b: Int8) -> Bool\n"
        "@_silgen_name(\"$s7W21DMod11u8_add_wrapys5UInt8VAD_ADtF\")\n"
        "func u8_add_wrap(_ a: UInt8, _ b: UInt8) -> UInt8\n"
        "@_silgen_name(\"$s7W21DMod13opt_cl_is_nilySbyycSgF\")\n"
        "func opt_cl_is_nil(_ cb: (() -> Void)?) -> Bool\n"
        "@_silgen_name(\"$s7W21DMod10make_bytesSays5UInt8VGyF\")\n"
        "func make_bytes() -> [UInt8]\n"
        "let bs = make_bytes()\n"
        "let ok1 = u8_gt(250, 5) && !u8_gt(5, 250)\n"
        "let ok2 = i8_lt(-5, 5) && !i8_lt(5, -5)\n"
        "let ok3 = u8_add_wrap(250, 10) == 4\n"
        "let ok4 = opt_cl_is_nil(nil) && !opt_cl_is_nil({})\n"
        "let ok5 = bs.count == 3 && bs[0] == 10 && bs[1] == 20 && bs[2] == 250\n"
        "print(ok1, ok2, ok3, ok4, ok5)\n"
    );

    char cmd[1024], out[2048];
    snprintf(cmd, sizeof(cmd), "swiftc -o %s %s %s 2>&1", exe, caller, obj);
    int crc = run_cmd_capture(cmd, out, sizeof(out));
    if (crc != 0) {
        printf("[FAIL] swiftc_abi_link: %s\n", out);
        g_fail++;
    } else {
        snprintf(cmd, sizeof(cmd), "timeout 5 %s 2>&1", exe);
        int rrc = run_cmd_capture(cmd, out, sizeof(out));
        check(rrc == 0 && strcmp(out, "true true true true true\n") == 0,
              "swiftc_644_abi_roundtrip", out);
    }
    unlink(obj); unlink(caller); unlink(exe);
}

/* ---- 3. RMOD2 round-trip: fixed-width ints, closures, nested types, static let, typealias ---- */
static void test_rmod2_completeness(void) {
    const char *path = "/tmp/w21d_test.rapidmod";
    unlink(path);

    static const RModFieldSpec hdr_fields[] = {
        { "version", "UInt8", 0, 1, 1, true },
        { "flags", "UInt16", 2, 2, 2, true },
        { "code", "Int32", 4, 4, 4, false },
        { "payload", "[UInt8]", 8, 8, 8, true },
        { "onDone", "(@MainActor @Sendable (UInt8) -> Void)?", 16, 16, 8, true },
    };
    static const RMod2MemberSpec hdr_members[] = {
        {
            .kind = RMOD2_MEMBER_LET,
            .name = "maxVersion",
            .type_or_ret = "UInt8",
            .value = "3",
            .flags = RMOD2_FLAG_STATIC,
        },
        {
            .kind = RMOD2_MEMBER_TYPEALIAS,
            .name = "RawCode",
            .type_or_ret = "UInt16",
            .flags = 0,
        },
    };
    static const RModStructSpec structs[] = {
        {
            .name = "Header",
            .size = 32, .align = 8, .stride = 32, .extra_inhabitants = 0,
            .fields = hdr_fields, .field_count = 5,
        },
        {
            .name = "Header.Tag",
            .size = 4, .align = 4, .stride = 4, .extra_inhabitants = 0,
            .fields = NULL, .field_count = 0,
        },
    };
    static const RMod2StructMetaSpec smeta[] = {
        {
            .swift_flags = RMOD2_FLAG_SENDABLE,
            .members = hdr_members, .member_count = 2,
        },
        {
            .swift_flags = RMOD2_FLAG_SENDABLE,
        },
    };
    static const RModConstSpec consts[] = {
        {
            .name = "ByteAlias",
            .type = "UInt8",
            .value = "UInt8",
            .flags = RMOD_CONST_FLAG_TYPEALIAS,
        },
        {
            .name = "CallbackAlias",
            .type = "(@Sendable () async throws -> Int)?",
            .value = "(@Sendable () async throws -> Int)?",
            .flags = RMOD_CONST_FLAG_TYPEALIAS,
        },
    };

    RMod2Spec spec;
    memset(&spec, 0, sizeof(spec));
    spec.base.module_name = "NetCore";
    spec.base.platform = "macos";
    spec.base.minos = "15.0";
    spec.base.structs = structs;
    spec.base.struct_count = 2;
    spec.base.consts = consts;
    spec.base.const_count = 2;
    spec.struct_meta = smeta;

    check(rmod2_write(path, &spec) == 0, "rmod2_write_w21d", "write failed");
    RMod *rm = rmod_open(path);
    check(rm != NULL && rmod_has_v2(rm), "rmod2_open_w21d", "open failed");
    if (!rm) return;

    const RModStruct *hs = rmod_find_struct(rm, "Header");
    const RModStruct *ns = rmod_find_struct(rm, "Header.Tag");
    const RMod2Member *sl = rmod_find_static_let(rm, "Header", "maxVersion");
    const char *ta_top = rmod_find_typealias(rm, "ByteAlias");
    const char *ta_cb = rmod_find_typealias(rm, "CallbackAlias");
    const char *ta_nested = rmod_find_typealias(rm, "Header.RawCode");
    check(hs && hs->size == 32 && ns && ns->size == 4
          && sl && strcmp(rmod_str(rm, sl->value_off), "3") == 0
          && ta_top && strcmp(ta_top, "UInt8") == 0
          && ta_cb && strstr(ta_cb, "async throws") != NULL
          && ta_nested && strcmp(ta_nested, "UInt16") == 0,
          "rmod2_lookup_helpers", "lookup mismatch");

    uint32_t sz = 0, al = 0, st = 0, xi = 0;
    bool nt = false;
    bool r_ok = true;
    r_ok = r_ok && rmod_resolve_type_layout(rm, "ByteAlias", &sz, &al, &st, &xi, &nt)
                && sz == 1 && al == 1 && st == 1 && !nt;
    r_ok = r_ok && rmod_resolve_type_layout(rm, "Header.RawCode", &sz, &al, &st, &xi, &nt)
                && sz == 2 && al == 2 && st == 2 && !nt;
    r_ok = r_ok && rmod_resolve_type_layout(rm, "CallbackAlias", &sz, &al, &st, &xi, &nt)
                && sz == 16 && al == 8 && st == 16 && xi == 0x7FFFFFFEu && nt;
    r_ok = r_ok && rmod_resolve_type_layout(rm, "Header.Tag", &sz, &al, &st, &xi, &nt)
                && sz == 4 && al == 4 && st == 4 && !nt;
    r_ok = r_ok && rmod_resolve_type_layout(rm, "Header", &sz, &al, &st, &xi, &nt)
                && sz == 32 && al == 8 && st == 32 && nt;
    r_ok = r_ok && rmod_type_is_nontrivial(rm, "Header");
    r_ok = r_ok && !rmod_type_is_nontrivial(rm, "ByteAlias");
    check(r_ok, "rmod2_layout_resolver", "layout resolver mismatch");

    rmod_close(rm);
    unlink(path);
}

int main(void) {
    test_typecheck_fixed_ints_and_closures();
    test_codegen_abi_and_swiftc_parity();
    test_rmod2_completeness();
    printf("\n=== test_wave21d: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
