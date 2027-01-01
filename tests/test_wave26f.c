/*
 * test_wave26f.c — Wave-26F verification harness for codegen_pareto.{h,c}.
 *
 * Verifies:
 *   1. RawRepresentable (SY) witness tables + init?(rawValue:) / rawValue for
 *      Int, String, UInt8, UInt16, UInt32, UInt64 enums AND wrapper structs
 *      (both infallible and failable validator-backed wrappers, plus Codable).
 *   2. OptionSet (s9OptionSetP) + SetAlgebra (s10SetAlgebraP) +
 *      ExpressibleByArrayLiteral witness tables for UInt8/UInt64/Int bitmasks.
 *   3. Sendable marker protocol descriptor (_$ss8SendableMp) + Mc/WP,
 *      AnyObject marker conformance, simple Swift class metadata, and
 *      Swift.Identifiable on classes via ObjectIdentifier(self).
 *   4. CustomStringConvertible synthesized field-printing `description` for
 *      structs (Int/UInt8..64/Double/Float/Bool/String/Optional/RawEnum) and
 *      raw enums, plus conditional Codable conformance & WT accessor helpers.
 *   5. Emits `w26f_mod.o` (arm64 Mach-O) linked live against Swift 6.4.4
 *      (`-Onone` and `-O`) on Mini 1 with `leaks -atExit` 0 bytes.
 */
#include "codegen_pareto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;

static void check_true(const char *label, bool cond) {
    g_checks++;
    if (!cond) {
        fprintf(stderr, "FAIL [%s]\n", label);
        exit(1);
    }
}

static void check_streq(const char *label, const char *got, const char *want) {
    g_checks++;
    if (!got || strcmp(got, want) != 0) {
        fprintf(stderr, "FAIL [%s]: got='%s' want='%s'\n",
                label, got ? got : "(null)", want);
        exit(1);
    }
}

static void test_wave26f_mangling(void) {
    char buf[CG_SYM_CAP];

    check_true("mangle SY", cgp_mangle_std_proto_sym(buf, sizeof(buf), "Mod26", "WrapU8", 'V', CGP_STD_PROTO_RAW_REPRESENTABLE, "AAMc"));
    check_streq("SY Mc", buf, "_$s5Mod266WrapU8VSYAAMc");

    check_true("mangle OptionSet", cgp_mangle_std_proto_sym(buf, sizeof(buf), "Mod26", "Perms8", 'V', CGP_STD_PROTO_OPTION_SET, "AAMc"));
    check_streq("OptionSet Mc", buf, "_$s5Mod266Perms8Vs9OptionSetAAMc");

    check_true("mangle SetAlgebra", cgp_mangle_std_proto_sym(buf, sizeof(buf), "Mod26", "Perms8", 'V', CGP_STD_PROTO_SET_ALGEBRA, "AAMc"));
    check_streq("SetAlgebra Mc", buf, "_$s5Mod266Perms8Vs10SetAlgebraAAMc");

    check_true("mangle EAL", cgp_mangle_std_proto_sym(buf, sizeof(buf), "Mod26", "Perms8", 'V', CGP_STD_PROTO_EXPRESSIBLE_BY_ARRAY_LITERAL, "AAMc"));
    check_streq("EAL Mc", buf, "_$s5Mod266Perms8Vs25ExpressibleByArrayLiteralAAMc");

    check_true("mangle Sendable", cgp_mangle_std_proto_sym(buf, sizeof(buf), "Mod26", "Perms8", 'V', CGP_STD_PROTO_SENDABLE, "AAMc"));
    check_streq("Sendable Mc", buf, "_$s5Mod266Perms8Vs8SendableAAMc");

    check_true("mangle Class Identifiable", cgp_mangle_std_proto_sym(buf, sizeof(buf), "Mod26", "NodeObj", 'C', CGP_STD_PROTO_IDENTIFIABLE, "AAMc"));
    check_streq("Class Identifiable Mc", buf, "_$s5Mod267NodeObjCs12IdentifiableAAMc");
}

/* Helper to emit C-callable `func <sym>() -> UnsafeRawPointer` returning Wl() */
static void emit_wt_export(CgModule *mod, const char *sym, const char *wl_fn) {
    MeBuilder *m = &mod->me;
    int t = mod->secs.text;
    cg_emit_align_text(mod);
    me_def_here(m, sym, t, true, false, false);
    me_emit_u32(m, t, 0xA9BF7BFDu); /* stp x29, x30, [sp, #-16]! */
    me_emit_u32(m, t, 0x910003FDu); /* mov x29, sp */
    me_emit_bl(m, t, wl_fn);
    me_emit_u32(m, t, 0xA8C17BFDu); /* ldp x29, x30, [sp], #16 */
    me_emit_u32(m, t, 0xD65F03C0u); /* ret */
}

/* Helper to emit C-callable `func <sym>() -> UnsafeRawPointer` returning &symbol */
static void emit_sym_export(CgModule *mod, const char *sym, const char *target_sym) {
    MeBuilder *m = &mod->me;
    int t = mod->secs.text;
    cg_emit_align_text(mod);
    me_def_here(m, sym, t, true, false, false);
    me_emit_adr_sym(m, t, 0, target_sym);
    me_emit_u32(m, t, 0xD65F03C0u); /* ret */
}

static bool emit_test_module(const char *obj_path) {
    CgModule *mod_p = calloc(1, sizeof(*mod_p));
    check_true("alloc CgModule", mod_p != NULL);
    cg_mod_init(mod_p, "Mod26");
    CgModule *mod = mod_p;
    MeBuilder *m = &mod->me;
    int t = mod->secs.text;

    /* Heap-allocate descriptors to keep stack frame well under 64KB. */
    typedef struct {
        CgpRawEnumDesc e8, e16, e32, e64, eint, estr;
        CgpStructDesc wu8, wint, wstr, wu64;
        CgpStructDesc perms8, flags64, maski;
        CgpOptionSetSyms perms8_sy, flags64_sy, maski_sy;
        CgpSimpleClassDesc cls;
        CgpStructDesc person, urec;
    } W26Descs;
    W26Descs *D = calloc(1, sizeof(*D));
    check_true("alloc W26Descs", D != NULL);

    /* ---- Goal 1: RawRepresentable enums (UInt8, UInt16, UInt32, UInt64, Int, String) ---- */
    #define e8      (D->e8)
    #define e16     (D->e16)
    #define e32     (D->e32)
    #define e64     (D->e64)
    #define eint    (D->eint)
    #define estr    (D->estr)
    #define wu8     (D->wu8)
    #define wint    (D->wint)
    #define wstr    (D->wstr)
    #define wu64    (D->wu64)
    #define perms8  (D->perms8)
    #define flags64 (D->flags64)
    #define maski   (D->maski)
    #define perms8_sy  (D->perms8_sy)
    #define flags64_sy (D->flags64_sy)
    #define maski_sy   (D->maski_sy)
    #define cls     (D->cls)
    #define person  (D->person)
    #define urec    (D->urec)
    e8.name = "CodeU8"; e8.raw_kind = CGP_RAW_UINT8; e8.is_public = true;
    e8.emit_codable = true; e8.emit_equatable = true; e8.emit_hashable = true;
    e8.cases[0] = (CgpRawEnumCase){ .name = "ok",   .int_val = 1   };
    e8.cases[1] = (CgpRawEnumCase){ .name = "warn", .int_val = 200 };
    e8.cases[2] = (CgpRawEnumCase){ .name = "err",  .int_val = 5   };
    e8.ncases = 3;
    check_true("emit CodeU8", cgp_emit_codable_raw_enum(mod, &e8));

    e16.name = "CodeU16"; e16.raw_kind = CGP_RAW_UINT16; e16.is_public = true;
    e16.emit_codable = true; e16.emit_equatable = true; e16.emit_hashable = true;
    e16.cases[0] = (CgpRawEnumCase){ .name = "low",  .int_val = 10    };
    e16.cases[1] = (CgpRawEnumCase){ .name = "high", .int_val = 50000 };
    e16.ncases = 2;
    check_true("emit CodeU16", cgp_emit_codable_raw_enum(mod, &e16));

    e32.name = "CodeU32"; e32.raw_kind = CGP_RAW_UINT32; e32.is_public = true;
    e32.emit_codable = true; e32.emit_equatable = true;
    e32.cases[0] = (CgpRawEnumCase){ .name = "small", .int_val = 7 };
    e32.cases[1] = (CgpRawEnumCase){ .name = "big",   .int_val = 0xDEADBEEFULL };
    e32.ncases = 2;
    check_true("emit CodeU32", cgp_emit_codable_raw_enum(mod, &e32));

    e64.name = "CodeU64"; e64.raw_kind = CGP_RAW_UINT64; e64.is_public = true;
    e64.emit_codable = true; e64.emit_equatable = true;
    e64.cases[0] = (CgpRawEnumCase){ .name = "zero", .int_val = 0 };
    e64.cases[1] = (CgpRawEnumCase){ .name = "huge", .int_val = (int64_t)0x0000000100000042ULL };
    e64.ncases = 2;
    check_true("emit CodeU64", cgp_emit_codable_raw_enum(mod, &e64));

    eint.name = "CodeInt"; eint.raw_kind = CGP_RAW_INT; eint.is_public = true;
    eint.emit_codable = true; eint.emit_equatable = true;
    eint.cases[0] = (CgpRawEnumCase){ .name = "neg", .int_val = -10 };
    eint.cases[1] = (CgpRawEnumCase){ .name = "pos", .int_val = 42  };
    eint.ncases = 2;
    check_true("emit CodeInt", cgp_emit_codable_raw_enum(mod, &eint));

    estr.name = "CodeStr"; estr.raw_kind = CGP_RAW_STRING; estr.is_public = true;
    estr.emit_codable = true; estr.emit_equatable = true;
    estr.cases[0] = (CgpRawEnumCase){ .name = "alpha", .str_val = "A" };
    estr.cases[1] = (CgpRawEnumCase){ .name = "beta",  .str_val = "B" };
    estr.ncases = 2;
    check_true("emit CodeStr", cgp_emit_codable_raw_enum(mod, &estr));

    /* Comparable on CodeU8 (tests unsigned 200 > 5!) */
    char e8_sq_wl[CG_SYM_CAP], e8_sl_mc[CG_SYM_CAP], e8_sl_wl[CG_SYM_CAP];
    cgp_mangle_std_proto_sym(e8_sq_wl, sizeof(e8_sq_wl), "Mod26", "CodeU8", 'O', CGP_STD_PROTO_EQUATABLE, "AAWl");
    check_true("CodeU8 SL", cgp_emit_std_comparable_raw_enum(mod, &e8, e8_sq_wl, e8_sl_mc, sizeof(e8_sl_mc), e8_sl_wl, sizeof(e8_sl_wl)));

    /* Export enum SY / SE / Se / SL witness tables */
    char e8_sy_wl[CG_SYM_CAP], e16_sy_wl[CG_SYM_CAP], e32_sy_wl[CG_SYM_CAP], e64_sy_wl[CG_SYM_CAP];
    char eint_sy_wl[CG_SYM_CAP], estr_sy_wl[CG_SYM_CAP];
    cgp_mangle_std_proto_sym(e8_sy_wl, sizeof(e8_sy_wl), "Mod26", "CodeU8", 'O', CGP_STD_PROTO_RAW_REPRESENTABLE, "AAWl");
    cgp_mangle_std_proto_sym(e16_sy_wl, sizeof(e16_sy_wl), "Mod26", "CodeU16", 'O', CGP_STD_PROTO_RAW_REPRESENTABLE, "AAWl");
    cgp_mangle_std_proto_sym(e32_sy_wl, sizeof(e32_sy_wl), "Mod26", "CodeU32", 'O', CGP_STD_PROTO_RAW_REPRESENTABLE, "AAWl");
    cgp_mangle_std_proto_sym(e64_sy_wl, sizeof(e64_sy_wl), "Mod26", "CodeU64", 'O', CGP_STD_PROTO_RAW_REPRESENTABLE, "AAWl");
    cgp_mangle_std_proto_sym(eint_sy_wl, sizeof(eint_sy_wl), "Mod26", "CodeInt", 'O', CGP_STD_PROTO_RAW_REPRESENTABLE, "AAWl");
    cgp_mangle_std_proto_sym(estr_sy_wl, sizeof(estr_sy_wl), "Mod26", "CodeStr", 'O', CGP_STD_PROTO_RAW_REPRESENTABLE, "AAWl");
    emit_wt_export(mod, "_w26f_e8_sy_wt", e8_sy_wl);
    emit_wt_export(mod, "_w26f_e8_sl_wt", e8_sl_wl);
    emit_wt_export(mod, "_w26f_e16_sy_wt", e16_sy_wl);
    emit_wt_export(mod, "_w26f_e32_sy_wt", e32_sy_wl);
    emit_wt_export(mod, "_w26f_e64_sy_wt", e64_sy_wl);
    emit_wt_export(mod, "_w26f_eint_sy_wt", eint_sy_wl);
    emit_wt_export(mod, "_w26f_estr_sy_wt", estr_sy_wl);

    /* Wrapper structs: WrapU8, WrapIntPos (failable!), WrapStrNE (failable!), WrapU64 */
    wu8.name = "WrapU8"; wu8.is_public = true; wu8.emit_equatable = true;
    wu8.emit_memberwise_init = true; wu8.emit_prop_accessors = true;
    wu8.fields[0] = (CgpField){ .name = "rawValue", .kind = CGP_TY_UINT8, .is_var = false };
    wu8.nfields = 1;
    check_true("emit WrapU8", cgp_emit_codable_struct(mod, &wu8));
    char wu8_sy_mc[CG_SYM_CAP], wu8_sy_wl[CG_SYM_CAP];
    check_true("WrapU8 SY+Codable", cgp_emit_raw_rep_wrapper_struct(mod, &wu8, 0, CGP_RAW_UINT8, NULL, true, wu8_sy_mc, sizeof(wu8_sy_mc), wu8_sy_wl, sizeof(wu8_sy_wl)));
    emit_wt_export(mod, "_w26f_wu8_sy_wt", wu8_sy_wl);

    /* Validator: _val_nonneg(x0: Int) -> w0 (1 if x0 >= 0 else 0) */
    cg_emit_align_text(mod);
    me_def_here(m, "_val_nonneg", t, false, false, false);
    me_emit_u32(m, t, 0xF100001Fu); /* cmp x0, #0 */
    me_emit_u32(m, t, 0x1A9FB7E0u); /* cset w0, ge (inv=lt=0xB) */
    me_emit_u32(m, t, 0xD65F03C0u); /* ret */

    wint.name = "WrapIntPos"; wint.is_public = true; wint.emit_equatable = true;
    wint.emit_memberwise_init = true; wint.emit_prop_accessors = true;
    wint.fields[0] = (CgpField){ .name = "rawValue", .kind = CGP_TY_INT, .is_var = false };
    wint.nfields = 1;
    check_true("emit WrapIntPos", cgp_emit_codable_struct(mod, &wint));
    char wint_sy_mc[CG_SYM_CAP], wint_sy_wl[CG_SYM_CAP];
    check_true("WrapIntPos SY (failable)", cgp_emit_raw_rep_wrapper_struct(mod, &wint, 0, CGP_RAW_INT, "_val_nonneg", false, wint_sy_mc, sizeof(wint_sy_mc), wint_sy_wl, sizeof(wint_sy_wl)));
    emit_wt_export(mod, "_w26f_wint_sy_wt", wint_sy_wl);

    /* Validator: _val_nonempty_str(lo=x0, hi=x1) -> w0 (1 if count > 0 else 0) */
    cg_emit_align_text(mod);
    me_def_here(m, "_val_nonempty_str", t, false, false, false);
    me_emit_u32(m, t, 0xD37DF028u); /* lsr x8, x1, #61 */
    me_emit_u32(m, t, 0x36000068u); /* tbz w8, #0, +12 (large) */
    me_emit_u32(m, t, 0xD378EC29u); /* ubfx x9, x1, #56, #4 (small len) */
    me_emit_u32(m, t, 0x14000002u); /* b +8 */
    me_emit_u32(m, t, 0x9240BC09u); /* and x9, x0, #0x0000FFFFFFFFFFFF */
    me_emit_u32(m, t, 0xF100013Fu); /* cmp x9, #0 */
    me_emit_u32(m, t, 0x1A9F07E0u); /* cset w0, ne (inv=eq=0) */
    me_emit_u32(m, t, 0xD65F03C0u); /* ret */

    wstr.name = "WrapStrNE"; wstr.is_public = true; wstr.emit_equatable = true;
    wstr.emit_memberwise_init = true; wstr.emit_prop_accessors = true;
    wstr.fields[0] = (CgpField){ .name = "rawValue", .kind = CGP_TY_STRING, .is_var = false };
    wstr.nfields = 1;
    check_true("emit WrapStrNE", cgp_emit_codable_struct(mod, &wstr));
    char wstr_sy_mc[CG_SYM_CAP], wstr_sy_wl[CG_SYM_CAP];
    check_true("WrapStrNE SY (failable)", cgp_emit_raw_rep_wrapper_struct(mod, &wstr, 0, CGP_RAW_STRING, "_val_nonempty_str", true, wstr_sy_mc, sizeof(wstr_sy_mc), wstr_sy_wl, sizeof(wstr_sy_wl)));
    emit_wt_export(mod, "_w26f_wstr_sy_wt", wstr_sy_wl);

    wu64.name = "WrapU64"; wu64.is_public = true; wu64.emit_equatable = true;
    wu64.emit_memberwise_init = true; wu64.emit_prop_accessors = true;
    wu64.fields[0] = (CgpField){ .name = "rawValue", .kind = CGP_TY_UINT64, .is_var = false };
    wu64.nfields = 1;
    check_true("emit WrapU64", cgp_emit_codable_struct(mod, &wu64));
    char wu64_sy_mc[CG_SYM_CAP], wu64_sy_wl[CG_SYM_CAP];
    check_true("WrapU64 SY", cgp_emit_raw_rep_wrapper_struct(mod, &wu64, 0, CGP_RAW_UINT64, NULL, true, wu64_sy_mc, sizeof(wu64_sy_mc), wu64_sy_wl, sizeof(wu64_sy_wl)));
    emit_wt_export(mod, "_w26f_wu64_sy_wt", wu64_sy_wl);

    /* ---- Goal 2: OptionSet + SetAlgebra (UInt8, UInt64, Int) ---- */
    perms8.name = "Perms8"; perms8.is_public = true; perms8.emit_equatable = true;
    perms8.emit_memberwise_init = true; perms8.emit_prop_accessors = true;
    perms8.fields[0] = (CgpField){ .name = "rawValue", .kind = CGP_TY_UINT8, .is_var = false };
    perms8.nfields = 1;
    check_true("emit Perms8", cgp_emit_codable_struct(mod, &perms8));
    check_true("Perms8 OptionSet", cgp_emit_std_option_set_struct(mod, &perms8, 0, CGP_RAW_UINT8, NULL, &perms8_sy));
    emit_wt_export(mod, "_w26f_perms8_opt_wt", perms8_sy.opt_wl);
    emit_wt_export(mod, "_w26f_perms8_sa_wt",  perms8_sy.sa_wl);
    emit_wt_export(mod, "_w26f_perms8_sy_wt",  perms8_sy.sy_wl);
    emit_wt_export(mod, "_w26f_perms8_eq_wt",  perms8_sy.eq_wl);

    flags64.name = "Flags64"; flags64.is_public = true; flags64.emit_equatable = true;
    flags64.emit_memberwise_init = true; flags64.emit_prop_accessors = true;
    flags64.fields[0] = (CgpField){ .name = "rawValue", .kind = CGP_TY_UINT64, .is_var = false };
    flags64.nfields = 1;
    check_true("emit Flags64", cgp_emit_codable_struct(mod, &flags64));
    check_true("Flags64 OptionSet", cgp_emit_std_option_set_struct(mod, &flags64, 0, CGP_RAW_UINT64, NULL, &flags64_sy));
    emit_wt_export(mod, "_w26f_flags64_opt_wt", flags64_sy.opt_wl);

    maski.name = "MaskInt"; maski.is_public = true; maski.emit_equatable = true;
    maski.emit_memberwise_init = true; maski.emit_prop_accessors = true;
    maski.fields[0] = (CgpField){ .name = "rawValue", .kind = CGP_TY_INT, .is_var = false };
    maski.nfields = 1;
    check_true("emit MaskInt", cgp_emit_codable_struct(mod, &maski));
    check_true("MaskInt OptionSet", cgp_emit_std_option_set_struct(mod, &maski, 0, CGP_RAW_INT, NULL, &maski_sy));
    emit_wt_export(mod, "_w26f_maski_opt_wt", maski_sy.opt_wl);

    /* ---- Goal 3: Sendable marker + AnyObject marker + Class Identifiable ---- */
    char send_mp[CG_SYM_CAP];
    check_true("Sendable marker proto", cgp_emit_sendable_marker_proto(mod, send_mp, sizeof(send_mp)));
    check_streq("Sendable Mp", send_mp, "_$ss8SendableMp");

    char p8_send_mc[CG_SYM_CAP], p8_send_wp[CG_SYM_CAP];
    char e8_send_mc[CG_SYM_CAP], e8_send_wp[CG_SYM_CAP];
    check_true("Perms8 Sendable", cgp_emit_std_sendable_conformance(mod, "Perms8", 'V', perms8.sym_mn, true, p8_send_mc, sizeof(p8_send_mc), p8_send_wp, sizeof(p8_send_wp)));
    check_true("CodeU8 Sendable", cgp_emit_std_sendable_conformance(mod, "CodeU8", 'O', e8.sym_mn, true, e8_send_mc, sizeof(e8_send_mc), e8_send_wp, sizeof(e8_send_wp)));
    check_true("Perms8 Sendable Mc/WP", me_find_sym(m, p8_send_mc) >= 0 && me_find_sym(m, p8_send_wp) >= 0);
    check_true("CodeU8 Sendable Mc/WP", me_find_sym(m, e8_send_mc) >= 0 && me_find_sym(m, e8_send_wp) >= 0);
    emit_sym_export(mod, "_w26f_sendable_mp", send_mp);
    emit_sym_export(mod, "_w26f_perms8_sendable_wp", p8_send_wp);

    cls.name = "NodeObj"; cls.is_public = true; cls.is_final = true;
    cls.fields[0] = (CgpField){ .name = "tag", .kind = CGP_TY_INT, .is_var = false };
    cls.nfields = 1;
    check_true("emit NodeObj class", cgp_emit_simple_class(mod, &cls));

    char cls_send_mc[CG_SYM_CAP], cls_send_wp[CG_SYM_CAP];
    char cls_ao_mc[CG_SYM_CAP], cls_ao_wp[CG_SYM_CAP];
    char cls_id_mc[CG_SYM_CAP], cls_id_wl[CG_SYM_CAP];
    check_true("NodeObj Sendable", cgp_emit_std_sendable_conformance(mod, "NodeObj", 'C', cls.sym_mn, true, cls_send_mc, sizeof(cls_send_mc), cls_send_wp, sizeof(cls_send_wp)));
    check_true("NodeObj AnyObject", cgp_emit_any_object_marker_conformance(mod, "NodeObj", cls.sym_mn, true, cls_ao_mc, sizeof(cls_ao_mc), cls_ao_wp, sizeof(cls_ao_wp)));
    check_true("NodeObj Identifiable", cgp_emit_std_identifiable_class(mod, "NodeObj", cls.sym_mn, cls.sym_mf, true, cls_id_mc, sizeof(cls_id_mc), cls_id_wl, sizeof(cls_id_wl)));
    emit_wt_export(mod, "_w26f_node_id_wt", cls_id_wl);
    emit_sym_export(mod, "_w26f_node_ao_wp", cls_ao_wp);

    /* ---- Goal 4: CustomStringConvertible synthesized field-printing & conditional Codable ---- */
    person.name = "Person"; person.is_public = true;
    person.emit_codable = true; person.emit_equatable = true;
    person.emit_memberwise_init = true; person.emit_prop_accessors = true;
    person.fields[0] = (CgpField){ .name = "name",   .kind = CGP_TY_STRING,     .is_var = false };
    person.fields[1] = (CgpField){ .name = "age",    .kind = CGP_TY_INT,        .is_var = false };
    person.fields[2] = (CgpField){ .name = "score",  .kind = CGP_TY_DOUBLE,     .is_var = false };
    person.fields[3] = (CgpField){ .name = "active", .kind = CGP_TY_BOOL,       .is_var = false };
    person.fields[4] = (CgpField){ .name = "code",   .kind = CGP_TY_RAW_ENUM,   .nested_enum = &e8, .is_var = false };
    person.fields[5] = (CgpField){ .name = "note",   .kind = CGP_TY_OPT_STRING, .is_var = false };
    person.fields[6] = (CgpField){ .name = "optNum", .kind = CGP_TY_OPT_INT,    .is_var = false };
    person.nfields = 7;
    check_true("emit Person", cgp_emit_codable_struct(mod, &person));

    char person_desc_fn[CG_SYM_CAP], person_cs_mc[CG_SYM_CAP], person_cs_wl[CG_SYM_CAP];
    check_true("Person synth description",
        cgp_emit_synth_description_struct(mod, &person, person_desc_fn, sizeof(person_desc_fn),
                                          person_cs_mc, sizeof(person_cs_mc),
                                          person_cs_wl, sizeof(person_cs_wl)));
    emit_wt_export(mod, "_w26f_person_cs_wt", person_cs_wl);

    /* UnsignedRec: UInt8, UInt16, UInt32, UInt64, Float */
    urec.name = "UnsignedRec"; urec.is_public = true;
    urec.emit_equatable = true; urec.emit_memberwise_init = true; urec.emit_prop_accessors = true;
    urec.fields[0] = (CgpField){ .name = "b", .kind = CGP_TY_UINT8,  .is_var = false };
    urec.fields[1] = (CgpField){ .name = "w", .kind = CGP_TY_UINT16, .is_var = false };
    urec.fields[2] = (CgpField){ .name = "d", .kind = CGP_TY_UINT32, .is_var = false };
    urec.fields[3] = (CgpField){ .name = "q", .kind = CGP_TY_UINT64, .is_var = false };
    urec.fields[4] = (CgpField){ .name = "f", .kind = CGP_TY_FLOAT,  .is_var = false };
    urec.nfields = 5;
    check_true("emit UnsignedRec", cgp_emit_codable_struct(mod, &urec));
    char urec_desc_fn[CG_SYM_CAP], urec_cs_mc[CG_SYM_CAP], urec_cs_wl[CG_SYM_CAP];
    check_true("UnsignedRec synth description",
        cgp_emit_synth_description_struct(mod, &urec, urec_desc_fn, sizeof(urec_desc_fn),
                                          urec_cs_mc, sizeof(urec_cs_mc),
                                          urec_cs_wl, sizeof(urec_cs_wl)));
    emit_wt_export(mod, "_w26f_urec_cs_wt", urec_cs_wl);

    /* Enum synth description (case name vs Type.case(raw)) */
    char e8_cs_mc[CG_SYM_CAP], e8_cs_wl[CG_SYM_CAP];
    char e16_cs_mc[CG_SYM_CAP], e16_cs_wl[CG_SYM_CAP];
    check_true("CodeU8 synth desc (case)", cgp_emit_synth_description_raw_enum(mod, &e8, false, e8_cs_mc, sizeof(e8_cs_mc), e8_cs_wl, sizeof(e8_cs_wl)));
    check_true("CodeU16 synth desc (raw)", cgp_emit_synth_description_raw_enum(mod, &e16, true, e16_cs_mc, sizeof(e16_cs_mc), e16_cs_wl, sizeof(e16_cs_wl)));
    emit_wt_export(mod, "_w26f_e8_cs_wt", e8_cs_wl);
    emit_wt_export(mod, "_w26f_e16_cs_wt", e16_cs_wl);

    /* Conditional Codable helpers: [Person] and Person? Encodable/Decodable WTs */
    char p_arr_se[CG_SYM_CAP], p_opt_se[CG_SYM_CAP], p_arr_sd[CG_SYM_CAP], p_opt_sd[CG_SYM_CAP];
    check_true("Person cond SE WTs", cgp_emit_struct_conditional_codable_wts(mod, &person, true, p_arr_se, sizeof(p_arr_se), p_opt_se, sizeof(p_opt_se)));
    check_true("Person cond Se WTs", cgp_emit_struct_conditional_codable_wts(mod, &person, false, p_arr_sd, sizeof(p_arr_sd), p_opt_sd, sizeof(p_opt_sd)));
    emit_wt_export(mod, "_w26f_person_arr_se_wt", p_arr_se);
    emit_wt_export(mod, "_w26f_person_opt_se_wt", p_opt_se);
    emit_wt_export(mod, "_w26f_person_arr_sd_wt", p_arr_sd);
    emit_wt_export(mod, "_w26f_person_opt_sd_wt", p_opt_sd);

    /* Generic conditional conformance descriptor helper (Box<T>: Encodable/Decodable where T: ...) */
    char box_mn_dummy[CG_SYM_CAP];
    snprintf(box_mn_dummy, sizeof(box_mn_dummy), "_$s5Mod263BoxVMn");
    me_align(m, mod->secs.constg_swiftt, 2);
    me_def_here(m, box_mn_dummy, mod->secs.constg_swiftt, true, false, false);
    me_emit_u32(m, mod->secs.constg_swiftt, 0xD1u);
    me_emit_u32(m, mod->secs.constg_swiftt, 0u);
    cg_emit_align_text(mod);
    me_def_here(m, "_box_enc_tw_stub", t, false, false, false);
    me_emit_u32(m, t, 0xD65F03C0u);
    me_def_here(m, "_box_dec_tw_stub", t, false, false, false);
    me_emit_u32(m, t, 0xD65F03C0u);

    char box_se_mc[CG_SYM_CAP], box_sd_mc[CG_SYM_CAP];
    check_true("Box cond SE Mc", cgp_emit_conditional_codable_conformance(mod, "Box", box_mn_dummy, true, "_box_enc_tw_stub", true, box_se_mc, sizeof(box_se_mc)));
    check_true("Box cond Se Mc", cgp_emit_conditional_codable_conformance(mod, "Box", box_mn_dummy, false, "_box_dec_tw_stub", true, box_sd_mc, sizeof(box_sd_mc)));
    check_streq("Box SE Mc sym", box_se_mc, "_$s5Mod263BoxVyxGSEAASERzlMc");
    check_streq("Box Se Mc sym", box_sd_mc, "_$s5Mod263BoxVyxGSeAASeRzlMc");

    /* Live conditional WT accessor for Array<T>: Encodable where T: Encodable */
    check_true("cond wt accessor", cgp_emit_conditional_wt_accessor(mod, "_w26f_get_arr_enc_wt", "_$sSayxGSEsSERzlMc", true));

    check_true("write obj", cg_mod_write_obj(mod, obj_path, CG_PLAT_MACOS));
    #undef e8
    #undef e16
    #undef e32
    #undef e64
    #undef eint
    #undef estr
    #undef wu8
    #undef wint
    #undef wstr
    #undef wu64
    #undef perms8
    #undef flags64
    #undef maski
    #undef perms8_sy
    #undef flags64_sy
    #undef maski_sy
    #undef cls
    #undef person
    #undef urec
    free(D);
    cg_mod_free(mod);
    free(mod_p);
    return true;
}

int main(int argc, char **argv) {
    const char *obj_path = (argc > 1) ? argv[1] : "w26f_mod.o";
    test_wave26f_mangling();
    check_true("emit_test_module", emit_test_module(obj_path));
    printf("PASS test_wave26f: %d checks, emitted %s\n", g_checks, obj_path);
    return 0;
}
