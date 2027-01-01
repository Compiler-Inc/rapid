/*
 * test_wave10c.c — Direct arm64 Mach-O emitter test driver for Wave-10C:
 *   - Multi-element tuple enum payloads (single-payload + multi-payload,
 *     POD + ARC + spare-bit packing + explicit tag bytes)
 *   - General structs containing scalars, Optionals, [Int]/[String],
 *     AnyObject ref, and Foundation/CoreGraphics value types (Date, UUID, URL, CGRect).
 *
 * Emits Wave10CMod .o directly via codegen_enum.c + codegen_abi.c.
 */
#include "../src/codegen_abi.h"
#include "../src/codegen_enum.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Tiny arm64 encoding helpers for @cdecl test factories ---- */
static inline uint32_t t_stp_pre(int rt1, int rt2, int imm_bytes) {
    int imm7 = (imm_bytes / 8) & 0x7F;
    return 0xA9800000u | ((uint32_t)imm7 << 15) | ((uint32_t)rt2 << 10) | (31u << 5) | (uint32_t)rt1;
}
static inline uint32_t t_ldp_post(int rt1, int rt2, int imm_bytes) {
    int imm7 = (imm_bytes / 8) & 0x7F;
    return 0xA8C00000u | ((uint32_t)imm7 << 15) | ((uint32_t)rt2 << 10) | (31u << 5) | (uint32_t)rt1;
}
static inline uint32_t t_stp_off(int rt1, int rt2, int off) {
    int imm7 = (off / 8) & 0x7F;
    return 0xA9000000u | ((uint32_t)imm7 << 15) | ((uint32_t)rt2 << 10) | (31u << 5) | (uint32_t)rt1;
}
static inline uint32_t t_ldp_off(int rt1, int rt2, int off) {
    int imm7 = (off / 8) & 0x7F;
    return 0xA9400000u | ((uint32_t)imm7 << 15) | ((uint32_t)rt2 << 10) | (31u << 5) | (uint32_t)rt1;
}
static inline uint32_t t_ldur_x(int rt, int rn, int simm9) {
    return 0xF8400000u | (((uint32_t)simm9 & 0x1FFu) << 12) | ((uint32_t)rn << 5) | (uint32_t)rt;
}
static inline uint32_t t_blr(int rn) { return 0xD63F0000u | ((uint32_t)rn << 5); }
static inline uint32_t t_ret(void) { return 0xD65F03C0u; }

/* Emit a helper C function: void w10c_zero_init_*(void *out) for testing, or
 * emit a C-ABI helper that calls the type's own VWT wug: uint32_t w10c_tag_<name>(const void *p) */
static void emit_vwt_tag_fn(CgModule *mod, const char *fn_sym, const char *n_sym) {
    MeBuilder *m = &mod->me;
    int t = mod->secs.text;
    cg_emit_align_text(mod);
    me_def_here(m, fn_sym, t, true, false, false);
    me_emit_u32(m, t, t_stp_pre(29, 30, -16));
    me_emit_u32(m, t, 0x910003FDu);
    me_emit_adr_sym(m, t, 8, n_sym);
    me_emit_u32(m, t, t_ldur_x(8, 8, -8));     /* wv */
    me_emit_u32(m, t, me_ldr_x_imm(8, 8, 88)); /* getEnumTag */
    me_emit_u32(m, t, t_blr(8));
    me_emit_u32(m, t, t_ldp_post(29, 30, 16));
    me_emit_u32(m, t, t_ret());
}

/* Emit a C-ABI helper: void w10c_inject_<name>(void *p, uint32_t tag) */
static void emit_vwt_inject_fn(CgModule *mod, const char *fn_sym, const char *n_sym) {
    MeBuilder *m = &mod->me;
    int t = mod->secs.text;
    cg_emit_align_text(mod);
    me_def_here(m, fn_sym, t, true, false, false);
    me_emit_u32(m, t, t_stp_pre(29, 30, -16));
    me_emit_u32(m, t, 0x910003FDu);
    me_emit_adr_sym(m, t, 8, n_sym);
    me_emit_u32(m, t, t_ldur_x(8, 8, -8));      /* wv */
    me_emit_u32(m, t, me_ldr_x_imm(8, 8, 104)); /* destructiveInjectEnumTag */
    me_emit_u32(m, t, t_blr(8));
    me_emit_u32(m, t, t_ldp_post(29, 30, 16));
    me_emit_u32(m, t, t_ret());
}

/* Emit a C-ABI helper: void w10c_copy_<name>(void *dst, const void *src) */
static void emit_vwt_copy_fn(CgModule *mod, const char *fn_sym, const char *n_sym) {
    MeBuilder *m = &mod->me;
    int t = mod->secs.text;
    cg_emit_align_text(mod);
    me_def_here(m, fn_sym, t, true, false, false);
    me_emit_u32(m, t, t_stp_pre(29, 30, -16));
    me_emit_u32(m, t, 0x910003FDu);
    me_emit_adr_sym(m, t, 2, n_sym);           /* x2 = meta */
    me_emit_u32(m, t, t_ldur_x(8, 2, -8));     /* wv */
    me_emit_u32(m, t, me_ldr_x_imm(8, 8, 16)); /* initializeWithCopy */
    me_emit_u32(m, t, t_blr(8));
    me_emit_u32(m, t, t_ldp_post(29, 30, 16));
    me_emit_u32(m, t, t_ret());
}

/* Emit a C-ABI helper: void w10c_destroy_<name>(void *val) */
static void emit_vwt_destroy_fn(CgModule *mod, const char *fn_sym, const char *n_sym) {
    MeBuilder *m = &mod->me;
    int t = mod->secs.text;
    cg_emit_align_text(mod);
    me_def_here(m, fn_sym, t, true, false, false);
    me_emit_u32(m, t, t_stp_pre(29, 30, -16));
    me_emit_u32(m, t, 0x910003FDu);
    me_emit_adr_sym(m, t, 1, n_sym);           /* x1 = meta */
    me_emit_u32(m, t, t_ldur_x(8, 1, -8));     /* wv */
    me_emit_u32(m, t, me_ldr_x_imm(8, 8, 8));  /* destroy */
    me_emit_u32(m, t, t_blr(8));
    me_emit_u32(m, t, t_ldp_post(29, 30, 16));
    me_emit_u32(m, t, t_ret());
}

/* Emit a C-ABI helper: bool w10c_eq_<name>(const void *lhs, const void *rhs) */
static void emit_eq_call_fn(CgModule *mod, const char *fn_sym, const char *eq_tw_sym) {
    MeBuilder *m = &mod->me;
    int t = mod->secs.text;
    cg_emit_align_text(mod);
    me_def_here(m, fn_sym, t, true, false, false);
    me_emit_u32(m, t, t_stp_pre(29, 30, -16));
    me_emit_u32(m, t, 0x910003FDu);
    me_emit_bl(m, t, eq_tw_sym);
    me_emit_u32(m, t, t_ldp_post(29, 30, 16));
    me_emit_u32(m, t, t_ret());
}

/* Emit a C-ABI helper: int64_t w10c_hash_<name>(const void *val) */
static void emit_hash_call_fn(CgModule *mod, const char *fn_sym, const char *hv_tw_sym) {
    MeBuilder *m = &mod->me;
    int t = mod->secs.text;
    cg_emit_align_text(mod);
    me_def_here(m, fn_sym, t, true, false, false);
    me_emit_u32(m, t, me_sub_imm(31, 31, 32));
    me_emit_u32(m, t, t_stp_off(20, 19, 0));
    me_emit_u32(m, t, t_stp_off(29, 30, 16));
    me_emit_u32(m, t, me_add_imm(29, 31, 16));
    me_emit_u32(m, t, me_mov_x(20, 0));
    me_emit_bl(m, t, hv_tw_sym);
    me_emit_u32(m, t, t_ldp_off(29, 30, 16));
    me_emit_u32(m, t, t_ldp_off(20, 19, 0));
    me_emit_u32(m, t, me_add_imm(31, 31, 32));
    me_emit_u32(m, t, t_ret());
}

static bool build_module(const char *out_path, CgPlatform plat) {
    CgModule mod;
    cg_mod_init(&mod, "Wave10CMod");

    /* Helper macros for concise, readable field declarations */
    #define GF_INT(nm)        { (nm), CG_GFIELD_INT,          0, 0, 0, 0, 0, 0, 0, true,  true,  NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0 }
    #define GF_DBL(nm)        { (nm), CG_GFIELD_DOUBLE,       0, 0, 0, 0, 0, 0, 0, true,  true,  NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0 }
    #define GF_CGF(nm)        { (nm), CG_GFIELD_CGFLOAT,      0, 0, 0, 0, 0, 0, 0, true,  true,  NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0 }
    #define GF_BOOL(nm)       { (nm), CG_GFIELD_BOOL,         0, 0, 0, 0, 0, 0, 0, true,  true,  NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0 }
    #define GF_STR(nm)        { (nm), CG_GFIELD_STRING,       0, 0, 0, 0, 0, 0, 0, false, true,  NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0 }
    #define GF_OPT_INT(nm)    { (nm), CG_GFIELD_OPT_INT,      0, 0, 0, 0, 0, 0, 0, true,  true,  NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0 }
    #define GF_OPT_BOOL(nm)   { (nm), CG_GFIELD_OPT_BOOL,     0, 0, 0, 0, 0, 0, 0, true,  true,  NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0 }
    #define GF_OPT_DBL(nm)    { (nm), CG_GFIELD_OPT_DOUBLE,   0, 0, 0, 0, 0, 0, 0, true,  true,  NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0 }
    #define GF_OPT_STR(nm)    { (nm), CG_GFIELD_OPT_STRING,   0, 0, 0, 0, 0, 0, 0, false, true,  NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0 }
    #define GF_ARR_INT(nm)    { (nm), CG_GFIELD_ARRAY_INT,    0, 0, 0, 0, 0, 0, 0, false, true,  NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0 }
    #define GF_ARR_STR(nm)    { (nm), CG_GFIELD_ARRAY_STRING, 0, 0, 0, 0, 0, 0, 0, false, true,  NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0 }
    #define GF_ANYOBJ(nm)     { (nm), CG_GFIELD_ANY_OBJECT,   0, 0, 0, 0, 0, 0, 0, false, true,  NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0 }
    #define GF_CLASS(nm)      { (nm), CG_GFIELD_CLASS_REF,    0, 0, 0, 0, 0, 0, 0, false, true,  NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0 }

    /* ================================================================
     * 1. Tuple-payload enums (9 types)
     * ================================================================ */

    /* SP_II: case rect(Int, Int); case empty */
    CgTupleEnumDesc e_sp_ii = {0};
    e_sp_ii.name = "SP_II"; e_sp_ii.is_equatable = e_sp_ii.is_hashable = e_sp_ii.is_public = true;
    e_sp_ii.cases[0].name = "rect";
    e_sp_ii.cases[0].fields[0] = (CgGenField)GF_INT(NULL);
    e_sp_ii.cases[0].fields[1] = (CgGenField)GF_INT(NULL);
    e_sp_ii.cases[0].nfields = 2;
    e_sp_ii.cases[1].name = "empty";
    e_sp_ii.cases[1].nfields = 0;
    e_sp_ii.ncases = 2;
    cg_emit_tuple_enum(&mod, &e_sp_ii);

    /* SP_IDB: case triple(Int, Double, Bool); case empty */
    CgTupleEnumDesc e_sp_idb = {0};
    e_sp_idb.name = "SP_IDB"; e_sp_idb.is_equatable = e_sp_idb.is_hashable = e_sp_idb.is_public = true;
    e_sp_idb.cases[0].name = "triple";
    e_sp_idb.cases[0].fields[0] = (CgGenField)GF_INT(NULL);
    e_sp_idb.cases[0].fields[1] = (CgGenField)GF_DBL(NULL);
    e_sp_idb.cases[0].fields[2] = (CgGenField)GF_BOOL(NULL);
    e_sp_idb.cases[0].nfields = 3;
    e_sp_idb.cases[1].name = "empty";
    e_sp_idb.cases[1].nfields = 0;
    e_sp_idb.ncases = 2;
    cg_emit_tuple_enum(&mod, &e_sp_idb);

    /* SP_SI: case pair(String, Int); case empty */
    CgTupleEnumDesc e_sp_si = {0};
    e_sp_si.name = "SP_SI"; e_sp_si.is_equatable = e_sp_si.is_hashable = e_sp_si.is_public = true;
    e_sp_si.cases[0].name = "pair";
    e_sp_si.cases[0].fields[0] = (CgGenField)GF_STR(NULL);
    e_sp_si.cases[0].fields[1] = (CgGenField)GF_INT(NULL);
    e_sp_si.cases[0].nfields = 2;
    e_sp_si.cases[1].name = "empty";
    e_sp_si.cases[1].nfields = 0;
    e_sp_si.ncases = 2;
    cg_emit_tuple_enum(&mod, &e_sp_si);

    /* SP_IS: case pair(Int, String); case e1; case e2 */
    CgTupleEnumDesc e_sp_is = {0};
    e_sp_is.name = "SP_IS"; e_sp_is.is_equatable = e_sp_is.is_hashable = e_sp_is.is_public = true;
    e_sp_is.cases[0].name = "pair";
    e_sp_is.cases[0].fields[0] = (CgGenField)GF_INT(NULL);
    e_sp_is.cases[0].fields[1] = (CgGenField)GF_STR(NULL);
    e_sp_is.cases[0].nfields = 2;
    e_sp_is.cases[1].name = "e1"; e_sp_is.cases[1].nfields = 0;
    e_sp_is.cases[2].name = "e2"; e_sp_is.cases[2].nfields = 0;
    e_sp_is.ncases = 3;
    cg_emit_tuple_enum(&mod, &e_sp_is);

    /* SP_SS: case both(String, String); case empty */
    CgTupleEnumDesc e_sp_ss = {0};
    e_sp_ss.name = "SP_SS"; e_sp_ss.is_equatable = e_sp_ss.is_hashable = e_sp_ss.is_public = true;
    e_sp_ss.cases[0].name = "both";
    e_sp_ss.cases[0].fields[0] = (CgGenField)GF_STR(NULL);
    e_sp_ss.cases[0].fields[1] = (CgGenField)GF_STR(NULL);
    e_sp_ss.cases[0].nfields = 2;
    e_sp_ss.cases[1].name = "empty"; e_sp_ss.cases[1].nfields = 0;
    e_sp_ss.ncases = 2;
    cg_emit_tuple_enum(&mod, &e_sp_ss);

    /* MP_Tuple: case empty; case rect(Int, Int); case pair(String, Int); case triple(Int, Double, Bool) */
    CgTupleEnumDesc e_mp = {0};
    e_mp.name = "MP_Tuple"; e_mp.is_equatable = e_mp.is_hashable = e_mp.is_public = true;
    e_mp.cases[0].name = "empty"; e_mp.cases[0].nfields = 0;
    e_mp.cases[1].name = "rect";
    e_mp.cases[1].fields[0] = (CgGenField)GF_INT(NULL);
    e_mp.cases[1].fields[1] = (CgGenField)GF_INT(NULL);
    e_mp.cases[1].nfields = 2;
    e_mp.cases[2].name = "pair";
    e_mp.cases[2].fields[0] = (CgGenField)GF_STR(NULL);
    e_mp.cases[2].fields[1] = (CgGenField)GF_INT(NULL);
    e_mp.cases[2].nfields = 2;
    e_mp.cases[3].name = "triple";
    e_mp.cases[3].fields[0] = (CgGenField)GF_INT(NULL);
    e_mp.cases[3].fields[1] = (CgGenField)GF_DBL(NULL);
    e_mp.cases[3].fields[2] = (CgGenField)GF_BOOL(NULL);
    e_mp.cases[3].nfields = 3;
    e_mp.ncases = 4;
    cg_emit_tuple_enum(&mod, &e_mp);

    /* MP_Tuple_NoARC: case empty; case rect(Int, Int); case triple(Int, Double, Bool) [spare-bit packed!] */
    CgTupleEnumDesc e_mp_na = {0};
    e_mp_na.name = "MP_Tuple_NoARC"; e_mp_na.is_equatable = e_mp_na.is_hashable = e_mp_na.is_public = true;
    e_mp_na.cases[0].name = "empty"; e_mp_na.cases[0].nfields = 0;
    e_mp_na.cases[1].name = "rect";
    e_mp_na.cases[1].fields[0] = (CgGenField)GF_INT(NULL);
    e_mp_na.cases[1].fields[1] = (CgGenField)GF_INT(NULL);
    e_mp_na.cases[1].nfields = 2;
    e_mp_na.cases[2].name = "triple";
    e_mp_na.cases[2].fields[0] = (CgGenField)GF_INT(NULL);
    e_mp_na.cases[2].fields[1] = (CgGenField)GF_DBL(NULL);
    e_mp_na.cases[2].fields[2] = (CgGenField)GF_BOOL(NULL);
    e_mp_na.cases[2].nfields = 3;
    e_mp_na.ncases = 3;
    cg_emit_tuple_enum(&mod, &e_mp_na);

    /* MP_Tuple_TwoEmpty: case e1; case e2; case p(Int, Int); case q(String, Int) */
    CgTupleEnumDesc e_mp_2e = {0};
    e_mp_2e.name = "MP_Tuple_TwoEmpty"; e_mp_2e.is_equatable = e_mp_2e.is_hashable = e_mp_2e.is_public = true;
    e_mp_2e.cases[0].name = "e1"; e_mp_2e.cases[0].nfields = 0;
    e_mp_2e.cases[1].name = "e2"; e_mp_2e.cases[1].nfields = 0;
    e_mp_2e.cases[2].name = "p";
    e_mp_2e.cases[2].fields[0] = (CgGenField)GF_INT(NULL);
    e_mp_2e.cases[2].fields[1] = (CgGenField)GF_INT(NULL);
    e_mp_2e.cases[2].nfields = 2;
    e_mp_2e.cases[3].name = "q";
    e_mp_2e.cases[3].fields[0] = (CgGenField)GF_STR(NULL);
    e_mp_2e.cases[3].fields[1] = (CgGenField)GF_INT(NULL);
    e_mp_2e.cases[3].nfields = 2;
    e_mp_2e.ncases = 4;
    cg_emit_tuple_enum(&mod, &e_mp_2e);

    /* MP_Tuple_Bools: case a(Bool, Bool); case b(Bool); case empty [2B spare-bit packed!] */
    CgTupleEnumDesc e_mp_b = {0};
    e_mp_b.name = "MP_Tuple_Bools"; e_mp_b.is_equatable = e_mp_b.is_hashable = e_mp_b.is_public = true;
    e_mp_b.cases[0].name = "a";
    e_mp_b.cases[0].fields[0] = (CgGenField)GF_BOOL(NULL);
    e_mp_b.cases[0].fields[1] = (CgGenField)GF_BOOL(NULL);
    e_mp_b.cases[0].nfields = 2;
    e_mp_b.cases[1].name = "b";
    e_mp_b.cases[1].fields[0] = (CgGenField)GF_BOOL(NULL);
    e_mp_b.cases[1].nfields = 1;
    e_mp_b.cases[2].name = "empty"; e_mp_b.cases[2].nfields = 0;
    e_mp_b.ncases = 3;
    cg_emit_tuple_enum(&mod, &e_mp_b);

    /* ================================================================
     * 2. General structs (5 types)
     * ================================================================ */

    /* ScalarOptStruct */
    CgGenStructDesc s_so = {0};
    s_so.name = "ScalarOptStruct"; s_so.is_equatable = s_so.is_hashable = s_so.is_public = true;
    s_so.fields[0] = (CgGenField)GF_INT("i");
    s_so.fields[1] = (CgGenField)GF_DBL("d");
    s_so.fields[2] = (CgGenField)GF_CGF("f");
    s_so.fields[3] = (CgGenField)GF_BOOL("b");
    s_so.fields[4] = (CgGenField)GF_STR("s");
    s_so.fields[5] = (CgGenField)GF_OPT_INT("oi");
    s_so.fields[6] = (CgGenField)GF_OPT_BOOL("ob");
    s_so.fields[7] = (CgGenField)GF_OPT_DBL("od");
    s_so.fields[8] = (CgGenField)GF_OPT_STR("os");
    s_so.nfields = 9;
    cg_emit_general_struct_metadata(&mod, &s_so);

    /* ArrayStruct */
    CgGenStructDesc s_arr = {0};
    s_arr.name = "ArrayStruct"; s_arr.is_equatable = s_arr.is_hashable = s_arr.is_public = true;
    s_arr.fields[0] = (CgGenField)GF_INT("id");
    s_arr.fields[1] = (CgGenField)GF_ARR_INT("nums");
    s_arr.fields[2] = (CgGenField)GF_ARR_STR("names");
    s_arr.fields[3] = (CgGenField)GF_STR("label");
    s_arr.nfields = 4;
    cg_emit_general_struct_metadata(&mod, &s_arr);

    /* FoundationStruct: Date, UUID, URL (resilient / ARC Foundation value types!) */
    CgGenStructDesc s_fnd = {0};
    s_fnd.name = "FoundationStruct"; s_fnd.is_equatable = s_fnd.is_hashable = s_fnd.is_public = true;
    s_fnd.fields[0] = (CgGenField)GF_INT("id");
    s_fnd.fields[1] = (CgGenField){
        .name = "created", .kind = CG_GFIELD_VALUE,
        .size = 8, .align = 8, .stride = 8, .is_pod = true, .is_var = true,
        .meta_accessor_sym = "_$s10Foundation4DateVMa",
        .mn_sym = "_$s10Foundation4DateVMn",
        .eq_sym = "_$s10Foundation4DateV2eeoiySbAC_ACtFZ",
        .hash_mc_sym = "_$s10Foundation4DateVSHAAMc",
    };
    s_fnd.fields[2] = (CgGenField){
        .name = "uuid", .kind = CG_GFIELD_VALUE,
        .size = 16, .align = 1, .stride = 16, .is_pod = true, .is_var = true,
        .meta_accessor_sym = "_$s10Foundation4UUIDVMa",
        .mn_sym = "_$s10Foundation4UUIDVMn",
        .eq_sym = "_$s10Foundation4UUIDV2eeoiySbAC_ACtFZ",
        .hash_mc_sym = "_$s10Foundation4UUIDVSHAAMc",
    };
    s_fnd.fields[3] = (CgGenField){
        .name = "url", .kind = CG_GFIELD_VALUE,
        .size = 16, .align = 8, .stride = 16, .is_pod = false, .is_var = true,
        .xi_count = 0, .xi_offset = 0, .xi_base = 0, .xi_kind = 0,
        .meta_accessor_sym = "_$s10Foundation3URLVMa",
        .mn_sym = "_$s10Foundation3URLVMn",
        .eq_sym = "_$s10Foundation3URLV2eeoiySbAC_ACtFZ",
        .hash_mc_sym = "_$s10Foundation3URLVSHAAMc",
    };
    s_fnd.fields[4] = (CgGenField)GF_STR("tag");
    s_fnd.nfields = 5;
    cg_emit_general_struct_metadata(&mod, &s_fnd);

    /* GeometryStruct: CGRect (32B POD) + String? */
    CgGenStructDesc s_geo = {0};
    s_geo.name = "GeometryStruct"; s_geo.is_equatable = true; s_geo.is_hashable = false; s_geo.is_public = true;
    s_geo.fields[0] = (CgGenField)GF_INT("id");
    s_geo.fields[1] = (CgGenField){
        .name = "bounds", .kind = CG_GFIELD_VALUE,
        .size = 32, .align = 8, .stride = 32, .is_pod = true, .is_var = true,
        .meta_sym = "_$sSo6CGRectVN",
        .mn_sym = "_$sSo6CGRectVMn",
        .eq_sym = "_CGRectEqualToRect",
    };
    s_geo.fields[2] = (CgGenField)GF_OPT_STR("note");
    s_geo.nfields = 3;
    cg_emit_general_struct_metadata(&mod, &s_geo);

    /* ClassHolderStruct: Class ref + AnyObject ref + String */
    CgGenStructDesc s_cls = {0};
    s_cls.name = "ClassHolderStruct"; s_cls.is_equatable = s_cls.is_hashable = s_cls.is_public = true;
    s_cls.fields[0] = (CgGenField)GF_INT("id");
    s_cls.fields[1] = (CgGenField)GF_CLASS("box");
    s_cls.fields[2] = (CgGenField)GF_ANYOBJ("obj");
    s_cls.fields[3] = (CgGenField)GF_STR("label");
    s_cls.nfields = 4;
    cg_emit_general_struct_metadata(&mod, &s_cls);
    /* Direct `==` symbol alias matching explicit `static func ==` in Wave10CMod.swift */
    emit_eq_call_fn(&mod, "_$s10Wave10CMod17ClassHolderStructV2eeoiySbAC_ACtFZ",
                    "_$s10Wave10CMod17ClassHolderStructVSQAASQ2eeoiySbx_xtFZTW");

    /* Emit tiny VWT/Eq/Hash probe entry points for direct C/Swift verification */
    emit_vwt_tag_fn(&mod, "_w10c_tag_MP_Tuple", "_$s10Wave10CMod8MP_TupleON");
    emit_vwt_inject_fn(&mod, "_w10c_inject_MP_Tuple", "_$s10Wave10CMod8MP_TupleON");
    emit_vwt_copy_fn(&mod, "_w10c_copy_MP_Tuple", "_$s10Wave10CMod8MP_TupleON");
    emit_vwt_destroy_fn(&mod, "_w10c_destroy_MP_Tuple", "_$s10Wave10CMod8MP_TupleON");
    emit_eq_call_fn(&mod, "_w10c_eq_MP_Tuple", "_$s10Wave10CMod8MP_TupleOSQAASQ2eeoiySbx_xtFZTW");
    emit_hash_call_fn(&mod, "_w10c_hash_MP_Tuple", "_$s10Wave10CMod8MP_TupleOSHAASH9hashValueSivgTW");

    emit_vwt_tag_fn(&mod, "_w10c_tag_MP_Tuple_NoARC", "_$s10Wave10CMod14MP_Tuple_NoARCON");
    emit_vwt_inject_fn(&mod, "_w10c_inject_MP_Tuple_NoARC", "_$s10Wave10CMod14MP_Tuple_NoARCON");
    emit_vwt_tag_fn(&mod, "_w10c_tag_MP_Tuple_Bools", "_$s10Wave10CMod14MP_Tuple_BoolsON");
    emit_vwt_inject_fn(&mod, "_w10c_inject_MP_Tuple_Bools", "_$s10Wave10CMod14MP_Tuple_BoolsON");

    emit_vwt_copy_fn(&mod, "_w10c_copy_FoundationStruct", "_$s10Wave10CMod16FoundationStructVN");
    emit_vwt_destroy_fn(&mod, "_w10c_destroy_FoundationStruct", "_$s10Wave10CMod16FoundationStructVN");
    emit_eq_call_fn(&mod, "_w10c_eq_FoundationStruct", "_$s10Wave10CMod16FoundationStructVSQAASQ2eeoiySbx_xtFZTW");
    emit_hash_call_fn(&mod, "_w10c_hash_FoundationStruct", "_$s10Wave10CMod16FoundationStructVSHAASH9hashValueSivgTW");

    bool ok = cg_mod_write_obj(&mod, out_path, plat);
    cg_mod_free(&mod);
    return ok;
}

int main(int argc, char **argv) {
    const char *out_path = "wave10c_out.o";
    CgPlatform plat = CG_PLAT_MACOS;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) out_path = argv[++i];
        else if (strcmp(argv[i], "--platform") == 0 && i + 1 < argc) {
            const char *p = argv[++i];
            if (strcmp(p, "ios-simulator") == 0) plat = CG_PLAT_IOS_SIM;
            else if (strcmp(p, "macos") == 0) plat = CG_PLAT_MACOS;
            else { fprintf(stderr, "unknown platform: %s\n", p); return 2; }
        }
    }
    if (!build_module(out_path, plat)) {
        fprintf(stderr, "build_module failed\n");
        return 1;
    }
    printf("Wrote %s (plat=%d)\n", out_path, (int)plat);
    return 0;
}
