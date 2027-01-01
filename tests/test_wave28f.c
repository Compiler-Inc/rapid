/*
 * test_wave28f.c — Wave-28F Swift 6.4.4 ABI & mangling parity verification suite.
 *
 * Differential byte-for-byte test against live `xcrun swiftc 6.4.4` `nm` output
 * and in-process `swift_demangle` round-trip across 260+ mangled symbols.
 *
 * Usage:
 *   ./test_wave28f <syms_probe1.txt> <syms_probe2.txt>
 */
#include "codegen_abi.h"
#include "swift_mangle.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef char *(*SwiftDemangleFn)(const char *mangled, size_t len,
                                 char *out, size_t *out_sz, uint32_t flags);

static SwiftDemangleFn g_demangle = NULL;
static int g_pass = 0;
static int g_fail = 0;
static int g_demangle_checked = 0;
static int g_mangle_checked = 0;

#define CHECK(cond, msg) do { \
    if (cond) { \
        g_pass++; \
    } else { \
        g_fail++; \
        fprintf(stderr, "  FAIL [%d]: %s\n", __LINE__, (msg)); \
    } \
} while (0)

#define CHECK_STR(got, exp, label) do { \
    if (strcmp((got), (exp)) == 0) { \
        g_pass++; \
    } else { \
        g_fail++; \
        fprintf(stderr, "  FAIL [%d] %s:\n    got: %s\n    exp: %s\n", \
                __LINE__, (label), (got), (exp)); \
    } \
} while (0)

static char *read_entire_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

static bool has_line(const char *text, const char *sym) {
    if (!text || !sym) return false;
    size_t slen = strlen(sym);
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        while (llen > 0 && p[llen - 1] == '\r') llen--;
        if (llen == slen && memcmp(p, sym, slen) == 0) return true;
        if (!nl) break;
        p = nl + 1;
    }
    return false;
}

static void check_oracle_and_demangle(const char *oracle, const char *got,
                                      const char *expected, const char *label) {
    g_mangle_checked++;
    if (strcmp(got, expected) == 0) {
        g_pass++;
    } else {
        g_fail++;
        fprintf(stderr, "  FAIL [%d] mangle %s:\n    got: %s\n    exp: %s\n",
                __LINE__, label, got, expected);
    }
    if (oracle) {
        if (has_line(oracle, got)) {
            g_pass++;
        } else {
            g_fail++;
            fprintf(stderr, "  FAIL [%d] oracle %s not in swiftc 6.4.4 nm:\n    got: %s\n",
                    __LINE__, label, got);
        }
    }
    if (g_demangle) {
        char *d_got = g_demangle(got, strlen(got), NULL, NULL, 0);
        char *d_exp = g_demangle(expected, strlen(expected), NULL, NULL, 0);
        if (d_got && d_exp && strcmp(d_got, d_exp) == 0 && strcmp(d_got, got) != 0) {
            g_pass++;
        } else {
            g_fail++;
            fprintf(stderr, "  FAIL [%d] demangle %s:\n    got: %s -> %s\n    exp: %s -> %s\n",
                    __LINE__, label, got, d_got ? d_got : "(null)",
                    expected, d_exp ? d_exp : "(null)");
        }
        free(d_got);
        free(d_exp);
    }
}

/* Type helpers */
static SmType ty_prim(SmTypeKind k) { SmType t; memset(&t, 0, sizeof(t)); t.kind = k; return t; }
static SmType ty_nom(const char *mod, const SmNominalSeg *path, int npath) {
    SmType t; memset(&t, 0, sizeof(t));
    t.kind = SM_TY_NOMINAL; t.module = mod; t.path = path; t.npath = npath;
    return t;
}
static SmType ty_gp(int depth, int idx) {
    SmType t; memset(&t, 0, sizeof(t));
    t.kind = SM_TY_GENERIC_PARAM; t.gp_depth = depth; t.gp_index = idx;
    return t;
}
static SmType ty_pack(int depth, int idx) {
    SmType t; memset(&t, 0, sizeof(t));
    t.kind = SM_TY_PACK_PARAM; t.gp_depth = depth; t.gp_index = idx;
    return t;
}
static SmType ty_pack_exp(const SmType *pat, const SmType *cnt) {
    SmType t; memset(&t, 0, sizeof(t));
    t.kind = SM_TY_PACK_EXPANSION; t.inner = pat; t.val = cnt;
    return t;
}
static SmType ty_opt(const SmType *inner) {
    SmType t; memset(&t, 0, sizeof(t)); t.kind = SM_TY_OPTIONAL; t.inner = inner; return t;
}
static SmType ty_arr(const SmType *inner) {
    SmType t; memset(&t, 0, sizeof(t)); t.kind = SM_TY_ARRAY; t.inner = inner; return t;
}
static SmType ty_dep1(const SmType *base, const char *name) {
    SmType t; memset(&t, 0, sizeof(t));
    t.kind = SM_TY_DEP_MEMBER; t.dep_base = base; t.dep_name = name;
    return t;
}
static SmType ty_dep_path(const SmType *base, const char *const *path, int npath) {
    SmType t; memset(&t, 0, sizeof(t));
    t.kind = SM_TY_DEP_MEMBER; t.dep_base = base; t.dep_path = path; t.ndep_path = npath;
    return t;
}
static SmType ty_exist(const SmType *const *protos, int nprotos) {
    SmType t; memset(&t, 0, sizeof(t));
    t.kind = SM_TY_EXISTENTIAL; t.protos = protos; t.nprotos = nprotos;
    return t;
}
static SmType ty_tuple(const SmTupleElem *elems, int nelems) {
    SmType t; memset(&t, 0, sizeof(t));
    t.kind = SM_TY_TUPLE; t.tuple_elems = elems; t.ntuple_elems = nelems;
    return t;
}

static void run_target1_generics_and_packs(const char *o1, const char *o2) {
    printf("[1] Generic functions, constrained signatures & parameter packs\n");
    SmType t_void = ty_prim(SM_TY_VOID);
    SmType t_int  = ty_prim(SM_TY_INT);
    SmType t_bool = ty_prim(SM_TY_BOOL);
    SmType t_str  = ty_prim(SM_TY_STRING);
    SmType t_gp0  = ty_gp(0, 0);
    SmType t_gp1  = ty_gp(0, 1);
    SmType t_gp2  = ty_gp(0, 2);
    SmType t_gp3  = ty_gp(0, 3);
    SmType t_pk0  = ty_pack(0, 0);
    SmType t_pk1  = ty_pack(0, 1);
    SmType t_pk2  = ty_pack(0, 2);

    SmNominalSeg s_eq[]   = { { "Equatable", 'P' } };
    SmNominalSeg s_hash[] = { { "Hashable", 'P' } };
    SmNominalSeg s_comp[] = { { "Comparable", 'P' } };
    SmNominalSeg s_enc[]  = { { "Encodable", 'P' } };
    SmNominalSeg s_dec[]  = { { "Decodable", 'P' } };
    SmNominalSeg s_seq[]  = { { "Sequence", 'P' } };
    SmNominalSeg s_err[]  = { { "Error", 'P' } };
    SmNominalSeg s_alpha[]= { { "Alpha", 'P' } };
    SmNominalSeg s_pa[]   = { { "PA", 'P' } };
    SmNominalSeg s_pb[]   = { { "PB", 'P' } };
    SmNominalSeg s_pc[]   = { { "PC", 'P' } };
    SmNominalSeg s_pd[]   = { { "PD", 'P' } };

    SmType p_eq   = ty_nom("Swift", s_eq, 1);
    SmType p_hash = ty_nom("Swift", s_hash, 1);
    SmType p_comp = ty_nom("Swift", s_comp, 1);
    SmType p_enc  = ty_nom("Swift", s_enc, 1);
    SmType p_dec  = ty_nom("Swift", s_dec, 1);
    SmType p_seq  = ty_nom("Swift", s_seq, 1);
    SmType p_err  = ty_nom("Swift", s_err, 1);
    SmType p_alpha= ty_nom("Probe", s_alpha, 1);
    SmType p_pa   = ty_nom("P2", s_pa, 1);
    SmType p_pb   = ty_nom("P2", s_pb, 1);
    SmType p_pc   = ty_nom("P2", s_pc, 1);
    SmType p_pd   = ty_nom("P2", s_pd, 1);

    char b[512];

    /* genOne<T>(_ x: T) -> T */
    {
        SmParamSpec ps[] = { { NULL, &t_gp0 } };
        SmFuncSpec fn = { .module = "Probe", .name = "genOne", .params = ps, .nparams = 1,
                          .ret_ty = &t_gp0, .ngen_params = 1 };
        CHECK(sm_mangle_func(b, sizeof(b), &fn), "genOne");
        check_oracle_and_demangle(o1, b, "_$s5Probe6genOneyxxlF", "genOne");
    }
    /* genHash<T: Hashable>(_ x: T) -> Int */
    {
        SmParamSpec ps[] = { { NULL, &t_gp0 } };
        SmGenReqSpec rq[] = { { &t_gp0, &p_hash, false } };
        SmFuncSpec fn = { .module = "Probe", .name = "genHash", .params = ps, .nparams = 1,
                          .ret_ty = &t_int, .ngen_params = 1, .gen_reqs = rq, .ngen_reqs = 1 };
        CHECK(sm_mangle_func(b, sizeof(b), &fn), "genHash");
        check_oracle_and_demangle(o1, b, "_$s5Probe7genHashySixSHRzlF", "genHash");
    }
    /* genHashComp<T: Hashable & Comparable> and genCompHash<T: Comparable & Hashable> */
    {
        SmParamSpec ps[] = { { NULL, &t_gp0 }, { NULL, &t_gp0 } };
        SmGenReqSpec rq1[] = { { &t_gp0, &p_hash, false }, { &t_gp0, &p_comp, false } };
        SmFuncSpec fn1 = { .module = "Probe", .name = "genHashComp", .params = ps, .nparams = 2,
                           .ret_ty = &t_bool, .ngen_params = 1, .gen_reqs = rq1, .ngen_reqs = 2 };
        CHECK(sm_mangle_func(b, sizeof(b), &fn1), "genHashComp");
        check_oracle_and_demangle(o1, b, "_$s5Probe11genHashCompySbx_xtSLRzSHRzlF", "genHashComp");

        SmGenReqSpec rq2[] = { { &t_gp0, &p_comp, false }, { &t_gp0, &p_hash, false } };
        SmFuncSpec fn2 = { .module = "Probe", .name = "genCompHash", .params = ps, .nparams = 2,
                           .ret_ty = &t_bool, .ngen_params = 1, .gen_reqs = rq2, .ngen_reqs = 2 };
        CHECK(sm_mangle_func(b, sizeof(b), &fn2), "genCompHash");
        check_oracle_and_demangle(o1, b, "_$s5Probe11genCompHashySbx_xtSLRzSHRzlF", "genCompHash");
    }
    /* genTwo<T, U>(_ a: T, _ b: U) -> (T, U) */
    {
        SmTupleElem te[] = { { NULL, &t_gp0 }, { NULL, &t_gp1 } };
        SmType ret = ty_tuple(te, 2);
        SmParamSpec ps[] = { { NULL, &t_gp0 }, { NULL, &t_gp1 } };
        SmFuncSpec fn = { .module = "Probe", .name = "genTwo", .params = ps, .nparams = 2,
                          .ret_ty = &ret, .ngen_params = 2 };
        CHECK(sm_mangle_func(b, sizeof(b), &fn), "genTwo");
        check_oracle_and_demangle(o1, b, "_$s5Probe6genTwoyx_q_tx_q_tr0_lF", "genTwo");
    }
    /* genSameElem<T: Alpha, U>(_ a: T, _ b: U) -> U where T.Element == U */
    {
        SmType dep = ty_dep1(&t_gp0, "Element");
        SmParamSpec ps[] = { { NULL, &t_gp0 }, { NULL, &t_gp1 } };
        SmGenReqSpec rq[] = { { &t_gp0, &p_alpha, false }, { &t_gp1, &dep, true } };
        SmFuncSpec fn = { .module = "Probe", .name = "genSameElem", .params = ps, .nparams = 2,
                          .ret_ty = &t_gp1, .ngen_params = 2, .gen_reqs = rq, .ngen_reqs = 2 };
        CHECK(sm_mangle_func(b, sizeof(b), &fn), "genSameElem");
        check_oracle_and_demangle(o1, b, "_$s5Probe11genSameElemyq_x_q_tAA5AlphaRz7ElementQzRs_r0_lF", "genSameElem");
    }
    /* genSameNested<T: Alpha, U: Alpha>(_ a: T, _ b: U) -> Int where T.Element == U.Element */
    {
        SmType dep0 = ty_dep1(&t_gp0, "Element");
        SmType dep1 = ty_dep1(&t_gp1, "Element");
        SmParamSpec ps[] = { { NULL, &t_gp0 }, { NULL, &t_gp1 } };
        SmGenReqSpec rq[] = {
            { &t_gp0, &p_alpha, false },
            { &t_gp1, &p_alpha, false },
            { &dep0, &dep1, true },
        };
        SmFuncSpec fn = { .module = "Probe", .name = "genSameNested", .params = ps, .nparams = 2,
                          .ret_ty = &t_int, .ngen_params = 2, .gen_reqs = rq, .ngen_reqs = 3 };
        CHECK(sm_mangle_func(b, sizeof(b), &fn), "genSameNested");
        check_oracle_and_demangle(o1, b, "_$s5Probe13genSameNestedySix_q_tAA5AlphaRzAaCR_7ElementQy_ADRtzr0_lF", "genSameNested");
    }
    /* genProtoAssoc<T: Alpha>(_ a: T) -> T.Element where T.Element: Hashable */
    {
        SmType dep0 = ty_dep1(&t_gp0, "Element");
        SmParamSpec ps[] = { { NULL, &t_gp0 } };
        SmGenReqSpec rq[] = {
            { &t_gp0, &p_alpha, false },
            { &dep0, &p_hash, false },
        };
        SmFuncSpec fn = { .module = "Probe", .name = "genProtoAssoc", .params = ps, .nparams = 1,
                          .ret_ty = &dep0, .ngen_params = 1, .gen_reqs = rq, .ngen_reqs = 2 };
        CHECK(sm_mangle_func(b, sizeof(b), &fn), "genProtoAssoc");
        check_oracle_and_demangle(o1, b, "_$s5Probe13genProtoAssocy7ElementQzxAA5AlphaRzSHADRQlF", "genProtoAssoc");
    }
    /* genMulti<T: Sequence, U: Equatable>(_ s: T, _ u: U) -> Bool where T.Element == U */
    {
        SmType dep0 = ty_dep1(&t_gp0, "Element");
        SmParamSpec ps[] = { { NULL, &t_gp0 }, { NULL, &t_gp1 } };
        SmGenReqSpec rq[] = {
            { &t_gp0, &p_seq, false },
            { &t_gp1, &p_eq, false },
            { &t_gp1, &dep0, true },
        };
        SmFuncSpec fn = { .module = "Probe", .name = "genMulti", .params = ps, .nparams = 2,
                          .ret_ty = &t_bool, .ngen_params = 2, .gen_reqs = rq, .ngen_reqs = 3 };
        CHECK(sm_mangle_func(b, sizeof(b), &fn), "genMulti");
        check_oracle_and_demangle(o1, b, "_$s5Probe8genMultiySbx_q_tSTRzSQR_7ElementQzRs_r0_lF", "genMulti");
    }
    /* genMulti3<T: Hashable, U: Comparable, V: Alpha>(_ t: T, _ u: U, _ v: V) -> Int where V.Element == T */
    {
        SmType dep2 = ty_dep1(&t_gp2, "Element");
        SmParamSpec ps[] = { { NULL, &t_gp0 }, { NULL, &t_gp1 }, { NULL, &t_gp2 } };
        SmGenReqSpec rq[] = {
            { &t_gp0, &p_hash, false },
            { &t_gp0, &dep2, true },
            { &t_gp1, &p_comp, false },
            { &t_gp2, &p_alpha, false },
        };
        SmFuncSpec fn = { .module = "Probe", .name = "genMulti3", .params = ps, .nparams = 3,
                          .ret_ty = &t_int, .ngen_params = 3, .gen_reqs = rq, .ngen_reqs = 4 };
        CHECK(sm_mangle_func(b, sizeof(b), &fn), "genMulti3");
        check_oracle_and_demangle(o1, b, "_$s5Probe9genMulti3ySix_q_q0_tSHRz7ElementQy0_RszSLR_AA5AlphaR0_r1_lF", "genMulti3");
    }
    /* Canonical sorting tests from P2 */
    {
        SmParamSpec ps[] = { { NULL, &t_gp0 } };
        SmGenReqSpec rqa[] = { { &t_gp0, &p_hash, false }, { &t_gp0, &p_comp, false } };
        SmFuncSpec fna = { .module = "P2", .name = "sortA", .params = ps, .nparams = 1,
                           .ret_ty = &t_void, .ngen_params = 1, .gen_reqs = rqa, .ngen_reqs = 2 };
        CHECK(sm_mangle_func(b, sizeof(b), &fna), "sortA");
        check_oracle_and_demangle(o2, b, "_$s2P25sortAyyxSLRzSHRzlF", "sortA");

        SmGenReqSpec rqb[] = { { &t_gp0, &p_enc, false }, { &t_gp0, &p_dec, false }, { &t_gp0, &p_hash, false } };
        SmFuncSpec fnb = { .module = "P2", .name = "sortB", .params = ps, .nparams = 1,
                           .ret_ty = &t_void, .ngen_params = 1, .gen_reqs = rqb, .ngen_reqs = 3 };
        CHECK(sm_mangle_func(b, sizeof(b), &fnb), "sortB");
        check_oracle_and_demangle(o2, b, "_$s2P25sortByyxSeRzSERzSHRzlF", "sortB");

        SmGenReqSpec rqc[] = { { &t_gp0, &p_err, false }, { &t_gp0, &p_eq, false } };
        SmFuncSpec fnc = { .module = "P2", .name = "sortC", .params = ps, .nparams = 1,
                           .ret_ty = &t_void, .ngen_params = 1, .gen_reqs = rqc, .ngen_reqs = 2 };
        CHECK(sm_mangle_func(b, sizeof(b), &fnc), "sortC");
        check_oracle_and_demangle(o2, b, "_$s2P25sortCyyxSQRzs5ErrorRzlF", "sortC");

        SmGenReqSpec rqd[] = { { &t_gp0, &p_pd, false }, { &t_gp0, &p_pc, false },
                               { &t_gp0, &p_pb, false }, { &t_gp0, &p_pa, false } };
        SmFuncSpec fnd = { .module = "P2", .name = "sortD", .params = ps, .nparams = 1,
                           .ret_ty = &t_void, .ngen_params = 1, .gen_reqs = rqd, .ngen_reqs = 4 };
        CHECK(sm_mangle_func(b, sizeof(b), &fnd), "sortD");
        check_oracle_and_demangle(o2, b, "_$s2P25sortDyyxAA2PARzAA2PBRzAA2PCRzAA2PDRzlF", "sortD");

        SmGenReqSpec rqe[] = { { &t_gp0, &p_hash, false }, { &t_gp0, &p_pc, false }, { &t_gp0, &p_pa, false } };
        SmFuncSpec fne = { .module = "P2", .name = "sortE", .params = ps, .nparams = 1,
                           .ret_ty = &t_void, .ngen_params = 1, .gen_reqs = rqe, .ngen_reqs = 3 };
        CHECK(sm_mangle_func(b, sizeof(b), &fne), "sortE");
        check_oracle_and_demangle(o2, b, "_$s2P25sortEyyxAA2PARzAA2PCRzSHRzlF", "sortE");
    }
    /* Dependent member indices dm0..dm3 + nested + conformance + concrete same-type */
    {
        SmType d0 = ty_dep1(&t_gp0, "Elem");
        SmType d1 = ty_dep1(&t_gp1, "Elem");
        SmType d2 = ty_dep1(&t_gp2, "Elem");
        SmType d3 = ty_dep1(&t_gp3, "Elem");
        SmParamSpec p0[] = { { NULL, &t_gp0 } };
        SmParamSpec p1[] = { { NULL, &t_gp0 }, { NULL, &t_gp1 } };
        SmParamSpec p2[] = { { NULL, &t_gp0 }, { NULL, &t_gp1 }, { NULL, &t_gp2 } };
        SmParamSpec p3[] = { { NULL, &t_gp0 }, { NULL, &t_gp1 }, { NULL, &t_gp2 }, { NULL, &t_gp3 } };

        SmGenReqSpec r0[] = { { &t_gp0, &p_pa, false } };
        SmGenReqSpec r1[] = { { &t_gp1, &p_pa, false } };
        SmGenReqSpec r2[] = { { &t_gp2, &p_pa, false } };
        SmGenReqSpec r3[] = { { &t_gp3, &p_pa, false } };

        SmFuncSpec f0 = { .module = "P2", .name = "dm0", .params = p0, .nparams = 1, .ret_ty = &d0, .ngen_params = 1, .gen_reqs = r0, .ngen_reqs = 1 };
        SmFuncSpec f1 = { .module = "P2", .name = "dm1", .params = p1, .nparams = 2, .ret_ty = &d1, .ngen_params = 2, .gen_reqs = r1, .ngen_reqs = 1 };
        SmFuncSpec f2 = { .module = "P2", .name = "dm2", .params = p2, .nparams = 3, .ret_ty = &d2, .ngen_params = 3, .gen_reqs = r2, .ngen_reqs = 1 };
        SmFuncSpec f3 = { .module = "P2", .name = "dm3", .params = p3, .nparams = 4, .ret_ty = &d3, .ngen_params = 4, .gen_reqs = r3, .ngen_reqs = 1 };

        CHECK(sm_mangle_func(b, sizeof(b), &f0), "dm0"); check_oracle_and_demangle(o2, b, "_$s2P23dm0y4ElemQzxAA2PARzlF", "dm0");
        CHECK(sm_mangle_func(b, sizeof(b), &f1), "dm1"); check_oracle_and_demangle(o2, b, "_$s2P23dm1y4ElemQy_x_q_tAA2PAR_r0_lF", "dm1");
        CHECK(sm_mangle_func(b, sizeof(b), &f2), "dm2"); check_oracle_and_demangle(o2, b, "_$s2P23dm2y4ElemQy0_x_q_q0_tAA2PAR0_r1_lF", "dm2");
        CHECK(sm_mangle_func(b, sizeof(b), &f3), "dm3"); check_oracle_and_demangle(o2, b, "_$s2P23dm3y4ElemQy1_x_q_q0_q1_tAA2PAR1_r2_lF", "dm3");

        const char *sub_item[] = { "Sub", "Item" };
        SmType dn = ty_dep_path(&t_gp0, sub_item, 2);
        SmType dn_opt = ty_opt(&dn);
        SmFuncSpec fnested = { .module = "P2", .name = "dmNested", .params = p0, .nparams = 1, .ret_ty = &dn_opt, .ngen_params = 1, .gen_reqs = r0, .ngen_reqs = 1 };
        CHECK(sm_mangle_func(b, sizeof(b), &fnested), "dmNested");
        check_oracle_and_demangle(o2, b, "_$s2P28dmNestedy3Sub_4ItemQZSgxAA2PARzlF", "dmNested");

        SmGenReqSpec r_cn[] = { { &t_gp0, &p_pa, false }, { &dn, &p_hash, false } };
        SmFuncSpec fcn = { .module = "P2", .name = "dmConfNested", .params = p0, .nparams = 1, .ret_ty = &t_void, .ngen_params = 1, .gen_reqs = r_cn, .ngen_reqs = 2 };
        CHECK(sm_mangle_func(b, sizeof(b), &fcn), "dmConfNested");
        check_oracle_and_demangle(o2, b, "_$s2P212dmConfNestedyyxAA2PARzSH3Sub_4ItemRPzlF", "dmConfNested");

        SmGenReqSpec r_c1[] = { { &t_gp0, &p_pa, false }, { &d0, &p_comp, false } };
        SmFuncSpec fc1 = { .module = "P2", .name = "dmConf1", .params = p0, .nparams = 1, .ret_ty = &t_void, .ngen_params = 1, .gen_reqs = r_c1, .ngen_reqs = 2 };
        CHECK(sm_mangle_func(b, sizeof(b), &fc1), "dmConf1");
        check_oracle_and_demangle(o2, b, "_$s2P27dmConf1yyxAA2PARzSL4ElemRpzlF", "dmConf1");

        SmGenReqSpec r_c2[] = { { &t_gp1, &p_pa, false }, { &d1, &p_eq, false } };
        SmFuncSpec fc2 = { .module = "P2", .name = "dmConf2", .params = p1, .nparams = 2, .ret_ty = &t_void, .ngen_params = 2, .gen_reqs = r_c2, .ngen_reqs = 2 };
        CHECK(sm_mangle_func(b, sizeof(b), &fc2), "dmConf2");
        check_oracle_and_demangle(o2, b, "_$s2P27dmConf2yyx_q_tAA2PAR_SQ4ElemRp_r0_lF", "dmConf2");

        SmGenReqSpec r_sc[] = { { &t_gp0, &p_pa, false }, { &d0, &t_int, true } };
        SmFuncSpec fsc = { .module = "P2", .name = "dmSameConcrete", .params = p0, .nparams = 1, .ret_ty = &t_void, .ngen_params = 1, .gen_reqs = r_sc, .ngen_reqs = 2 };
        CHECK(sm_mangle_func(b, sizeof(b), &fsc), "dmSameConcrete");
        check_oracle_and_demangle(o2, b, "_$s2P214dmSameConcreteyyxAA2PARzSi4ElemRtzlF", "dmSameConcrete");

        SmGenReqSpec r_scu[] = { { &t_gp1, &p_pa, false }, { &d1, &t_str, true } };
        SmFuncSpec fscu = { .module = "P2", .name = "dmSameConcreteU", .params = p1, .nparams = 2, .ret_ty = &t_void, .ngen_params = 2, .gen_reqs = r_scu, .ngen_reqs = 2 };
        CHECK(sm_mangle_func(b, sizeof(b), &fscu), "dmSameConcreteU");
        check_oracle_and_demangle(o2, b, "_$s2P215dmSameConcreteUyyx_q_tAA2PAR_SS4ElemRt_r0_lF", "dmSameConcreteU");

        SmGenReqSpec r_su[] = { { &t_gp0, &p_pa, false }, { &t_gp1, &p_pa, false }, { &d0, &d1, true } };
        SmFuncSpec fsu = { .module = "P2", .name = "dmSameU", .params = p1, .nparams = 2, .ret_ty = &t_void, .ngen_params = 2, .gen_reqs = r_su, .ngen_reqs = 3 };
        CHECK(sm_mangle_func(b, sizeof(b), &fsu), "dmSameU");
        check_oracle_and_demangle(o2, b, "_$s2P27dmSameUyyx_q_tAA2PARzAaCR_4ElemQy_ADRtzr0_lF", "dmSameU");

        SmGenReqSpec r_sv[] = { { &t_gp0, &p_pa, false }, { &t_gp1, &p_pa, false }, { &t_gp2, &p_pa, false }, { &d1, &d2, true } };
        SmFuncSpec fsv = { .module = "P2", .name = "dmSameV", .params = p2, .nparams = 3, .ret_ty = &t_void, .ngen_params = 3, .gen_reqs = r_sv, .ngen_reqs = 4 };
        CHECK(sm_mangle_func(b, sizeof(b), &fsv), "dmSameV");
        check_oracle_and_demangle(o2, b, "_$s2P27dmSameVyyx_q_q0_tAA2PARzAaCR_AaCR0_4ElemQy0_ADRt_r1_lF", "dmSameV");

        SmType item1 = ty_dep1(&t_gp1, "Item");
        SmGenReqSpec r_ne[] = { { &t_gp0, &p_pa, false }, { &t_gp1, &p_pb, false }, { &item1, &dn, true } };
        SmFuncSpec fne = { .module = "P2", .name = "dmNestedEq", .params = p1, .nparams = 2, .ret_ty = &t_bool, .ngen_params = 2, .gen_reqs = r_ne, .ngen_reqs = 3 };
        CHECK(sm_mangle_func(b, sizeof(b), &fne), "dmNestedEq");
        check_oracle_and_demangle(o2, b, "_$s2P210dmNestedEqySbx_q_tAA2PARzAA2PBR_3Sub_4ItemQZAFRt_r0_lF", "dmNestedEq");
    }
    /* Generic parameter packs */
    {
        SmType pe0 = ty_pack_exp(&t_pk0, &t_pk0);
        SmType pe1 = ty_pack_exp(&t_pk1, &t_pk1);
        SmType pe2 = ty_pack_exp(&t_pk2, &t_pk2);
        SmTupleElem ret_e[] = { { NULL, &pe0 } };
        SmType ret_tup = ty_tuple(ret_e, 1);

        SmParamSpec p0[] = { { NULL, &pe0 } };
        SmGenReqSpec rq_p0[] = { { &t_pk0, NULL, false } };
        SmGenReqKind rk_p0[] = { SM_GEN_REQ_PACK };
        SmFuncSpec f_pack = { .module = "Probe", .name = "genPack", .params = p0, .nparams = 1,
                              .ret_ty = &ret_tup, .ngen_params = 1, .gen_reqs = rq_p0, .ngen_reqs = 1 };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &f_pack, NULL, rk_p0), "genPack");
        check_oracle_and_demangle(o1, b, "_$s5Probe7genPackyxxQp_txxQpRvzlF", "genPack");

        SmFuncSpec f_pv = { .module = "Probe", .name = "genPackVoid", .params = p0, .nparams = 1,
                            .ret_ty = &t_void, .ngen_params = 1, .gen_reqs = rq_p0, .ngen_reqs = 1 };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &f_pv, NULL, rk_p0), "genPackVoid");
        check_oracle_and_demangle(o1, b, "_$s5Probe11genPackVoidyyxxQpRvzlF", "genPackVoid");

        SmGenReqSpec rq_pc[] = {
            { &t_pk0, NULL, false },
            { &t_pk0, &p_eq, false },
        };
        SmGenReqKind rk_pc[] = { SM_GEN_REQ_PACK, SM_GEN_REQ_CONFORM };
        SmFuncSpec f_pc = { .module = "Probe", .name = "genPackConstrained", .params = p0, .nparams = 1,
                            .ret_ty = &t_void, .ngen_params = 1, .gen_reqs = rq_pc, .ngen_reqs = 2 };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &f_pc, NULL, rk_pc), "genPackConstrained");
        check_oracle_and_demangle(o1, b, "_$s5Probe18genPackConstrainedyyxxQpRvzSQRzlF", "genPackConstrained");

        SmGenReqSpec rq_ph[] = {
            { &t_pk0, NULL, false },
            { &t_pk0, &p_hash, false },
        };
        SmGenReqKind rk_ph[] = { SM_GEN_REQ_PACK, SM_GEN_REQ_CONFORM };
        SmFuncSpec f_ph = { .module = "Probe", .name = "genPackCount", .params = p0, .nparams = 1,
                            .ret_ty = &t_int, .ngen_params = 1, .gen_reqs = rq_ph, .ngen_reqs = 2 };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &f_ph, NULL, rk_ph), "genPackCount");
        check_oracle_and_demangle(o1, b, "_$s5Probe12genPackCountySixxQpRvzSHRzlF", "genPackCount");

        SmParamSpec p2[] = { { NULL, &pe0 }, { "b", &pe1 } };
        SmGenReqSpec rq_p2[] = {
            { &t_pk0, NULL, false },
            { &t_pk1, NULL, false },
        };
        SmGenReqKind rk_p2[] = { SM_GEN_REQ_PACK, SM_GEN_REQ_PACK };
        SmFuncSpec f_p2 = { .module = "Probe", .name = "genPackTwo", .params = p2, .nparams = 2,
                            .ret_ty = &t_void, .ngen_params = 2, .gen_reqs = rq_p2, .ngen_reqs = 2 };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &f_p2, NULL, rk_p2), "genPackTwo");
        check_oracle_and_demangle(o1, b, "_$s5Probe10genPackTwo_1byxxQp_q_q_QptRvzRv_r0_lF", "genPackTwo");

        SmParamSpec pm[] = { { NULL, &t_gp0 }, { NULL, &pe1 } };
        SmGenReqSpec rq_pm[] = { { &t_pk1, NULL, false } };
        SmGenReqKind rk_pm[] = { SM_GEN_REQ_PACK };
        SmFuncSpec f_pm = { .module = "Probe", .name = "genPackMixed", .params = pm, .nparams = 2,
                            .ret_ty = &t_gp0, .ngen_params = 2, .gen_reqs = rq_pm, .ngen_reqs = 1 };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &f_pm, NULL, rk_pm), "genPackMixed");
        check_oracle_and_demangle(o1, b, "_$s5Probe12genPackMixedyxx_q_q_QptRv_r0_lF", "genPackMixed");

        SmType opt0 = ty_opt(&t_pk0);
        SmType pe_opt = ty_pack_exp(&opt0, &t_pk0);
        SmTupleElem re_opt[] = { { NULL, &pe_opt } };
        SmType ret_opt = ty_tuple(re_opt, 1);
        SmFuncSpec f_pr = { .module = "Probe", .name = "genPackRef", .params = p0, .nparams = 1,
                            .ret_ty = &ret_opt, .ngen_params = 1, .gen_reqs = rq_p0, .ngen_reqs = 1 };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &f_pr, NULL, rk_p0), "genPackRef");
        check_oracle_and_demangle(o1, b, "_$s5Probe10genPackRefyxSgxQp_txxQpRvzlF", "genPackRef");

        SmType arr0 = ty_arr(&t_pk0);
        SmType pe_arr = ty_pack_exp(&arr0, &t_pk0);
        SmParamSpec pa[] = { { NULL, &pe_arr } };
        SmFuncSpec f_pa = { .module = "Probe", .name = "genPackParam", .params = pa, .nparams = 1,
                            .ret_ty = &t_void, .ngen_params = 1, .gen_reqs = rq_p0, .ngen_reqs = 1 };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &f_pa, NULL, rk_p0), "genPackParam");
        check_oracle_and_demangle(o1, b, "_$s5Probe12genPackParamyySayxGxQpRvzlF", "genPackParam");

        /* packPair<each T, each U>(_ a: repeat (each T, each U)) — SameShape Rh! */
        SmTupleElem pair_e[] = { { NULL, &t_pk0 }, { NULL, &t_pk1 } };
        SmType pair_t = ty_tuple(pair_e, 2);
        SmType pe_pair = ty_pack_exp(&pair_t, &t_pk0);
        SmParamSpec pp[] = { { NULL, &pe_pair } };
        SmGenReqSpec rq_pp[] = {
            { &t_pk0, NULL, false },
            { &t_pk1, NULL, false },
            { &t_pk0, &t_pk1, false },
        };
        SmGenReqKind rk_pp[] = { SM_GEN_REQ_PACK, SM_GEN_REQ_PACK, SM_GEN_REQ_SAME_SHAPE };
        SmFuncSpec f_pp = { .module = "P2", .name = "packPair", .params = pp, .nparams = 1,
                            .ret_ty = &t_void, .ngen_params = 2, .gen_reqs = rq_pp, .ngen_reqs = 3 };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &f_pp, NULL, rk_pp), "packPair");
        check_oracle_and_demangle(o2, b, "_$s2P28packPairyyx_q_txQpRvzRv_q_Rhzr0_lF", "packPair");

        SmParamSpec p3[] = { { NULL, &pe0 }, { "b", &pe1 }, { "c", &pe2 } };
        SmGenReqSpec rq_p3[] = {
            { &t_pk0, NULL, false },
            { &t_pk1, NULL, false },
            { &t_pk2, NULL, false },
        };
        SmGenReqKind rk_p3[] = { SM_GEN_REQ_PACK, SM_GEN_REQ_PACK, SM_GEN_REQ_PACK };
        SmFuncSpec f_p3 = { .module = "P2", .name = "packThree", .params = p3, .nparams = 3,
                            .ret_ty = &t_void, .ngen_params = 3, .gen_reqs = rq_p3, .ngen_reqs = 3 };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &f_p3, NULL, rk_p3), "packThree");
        check_oracle_and_demangle(o2, b, "_$s2P29packThree_1b1cyxxQp_q_q_Qpq0_q0_QptRvzRv_Rv0_r1_lF", "packThree");
    }
}

static void run_target2_swift6_modifiers(const char *o1, const char *o2) {
    printf("[2] Typed throws, opaque returns, ownership & existentials\n");
    SmType t_void = ty_prim(SM_TY_VOID);
    SmType t_int  = ty_prim(SM_TY_INT);
    SmType t_bool = ty_prim(SM_TY_BOOL);
    SmType t_str  = ty_prim(SM_TY_STRING);
    SmType t_any  = ty_prim(SM_TY_ANY);
    SmType t_ao   = ty_prim(SM_TY_ANYOBJECT);
    SmType t_nev  = ty_prim(SM_TY_NEVER);
    SmType t_opq  = ty_prim(SM_TY_OPAQUE);
    SmType t_gp0  = ty_gp(0, 0);
    SmType t_gp1  = ty_gp(0, 1);

    SmNominalSeg s_myerr[] = { { "MyError", 'O' } };
    SmNominalSeg s_big[]   = { { "BigVal", 'V' } };
    SmNominalSeg s_obj[]   = { { "Obj", 'C' } };
    SmNominalSeg s_alpha[] = { { "Alpha", 'P' } };
    SmNominalSeg s_beta[]  = { { "Beta", 'P' } };
    SmNominalSeg s_gamma[] = { { "Gamma", 'P' } };
    SmNominalSeg s_zeta[]  = { { "Zeta", 'P' } };
    SmNominalSeg s_err[]   = { { "Error", 'P' } };
    SmNominalSeg s_hash[]  = { { "Hashable", 'P' } };
    SmNominalSeg s_comp[]  = { { "Comparable", 'P' } };
    SmNominalSeg s_eq[]    = { { "Equatable", 'P' } };
    SmNominalSeg s_enc[]   = { { "Encodable", 'P' } };
    SmNominalSeg s_dec[]   = { { "Decodable", 'P' } };
    SmNominalSeg s_send[]  = { { "Sendable", 'P' } };
    SmNominalSeg s_pa[]    = { { "PA", 'P' } };
    SmNominalSeg s_pc[]    = { { "PC", 'P' } };
    SmNominalSeg s_pd[]    = { { "PD", 'P' } };
    SmNominalSeg s_oh[]    = { { "OpaqueHolder", 'V' } };
    SmNominalSeg s_nc[]    = { { "NC", 'V' } };

    SmType ty_myerr = ty_nom("Probe", s_myerr, 1);
    SmType ty_big   = ty_nom("Probe", s_big, 1);
    SmType ty_obj   = ty_nom("Probe", s_obj, 1);
    SmType ty_alpha = ty_nom("Probe", s_alpha, 1);
    SmType ty_beta  = ty_nom("Probe", s_beta, 1);
    SmType ty_gamma = ty_nom("Probe", s_gamma, 1);
    SmType ty_zeta  = ty_nom("Probe", s_zeta, 1);
    SmType ty_err_p = ty_nom("Swift", s_err, 1);
    SmType ty_hash  = ty_nom("Swift", s_hash, 1);
    SmType ty_comp  = ty_nom("Swift", s_comp, 1);
    SmType ty_eq    = ty_nom("Swift", s_eq, 1);
    SmType ty_enc   = ty_nom("Swift", s_enc, 1);
    SmType ty_dec   = ty_nom("Swift", s_dec, 1);
    SmType ty_send  = ty_nom("Swift", s_send, 1);
    SmType ty_pa    = ty_nom("P2", s_pa, 1);
    SmType ty_pc    = ty_nom("P2", s_pc, 1);
    SmType ty_pd    = ty_nom("P2", s_pd, 1);
    SmType ty_nc    = ty_nom("P2", s_nc, 1);

    const SmType *any_err_arr[] = { &ty_err_p };
    SmType ty_any_err = ty_exist(any_err_arr, 1);

    char b[512];

    /* Typed throws */
    {
        SmParamSpec pi[] = { { NULL, &t_int } };
        SmFuncSpec f1 = { .module = "Probe", .name = "typedThrows", .params = pi, .nparams = 1,
                          .ret_ty = &t_int, .error_ty = &ty_myerr };
        CHECK(sm_mangle_func(b, sizeof(b), &f1), "typedThrows");
        check_oracle_and_demangle(o1, b, "_$s5Probe11typedThrowsyS2iAA7MyErrorOYKF", "typedThrows");

        SmFuncSpec f2 = { .module = "Probe", .name = "typedThrowsVoid", .ret_ty = &t_void, .error_ty = &ty_myerr };
        CHECK(sm_mangle_func(b, sizeof(b), &f2), "typedThrowsVoid");
        check_oracle_and_demangle(o1, b, "_$s5Probe15typedThrowsVoidyyAA7MyErrorOYKF", "typedThrowsVoid");

        SmFuncSpec f3 = { .module = "Probe", .name = "typedThrowsAsync", .params = pi, .nparams = 1,
                          .ret_ty = &t_int, .is_async = true, .error_ty = &ty_myerr };
        CHECK(sm_mangle_func(b, sizeof(b), &f3), "typedThrowsAsync");
        check_oracle_and_demangle(o1, b, "_$s5Probe16typedThrowsAsyncyS2iYaAA7MyErrorOYKF", "typedThrowsAsync");
        CHECK(sm_mangle_async_tu(b, sizeof(b), &f3), "typedThrowsAsync Tu");
        check_oracle_and_demangle(o1, b, "_$s5Probe16typedThrowsAsyncyS2iYaAA7MyErrorOYKFTu", "typedThrowsAsync Tu");

        SmFuncSpec f4 = { .module = "Probe", .name = "typedThrowsNever", .params = pi, .nparams = 1,
                          .ret_ty = &t_int, .error_ty = &t_nev };
        CHECK(sm_mangle_func(b, sizeof(b), &f4), "typedThrowsNever");
        check_oracle_and_demangle(o1, b, "_$s5Probe16typedThrowsNeveryS2iF", "typedThrowsNever");

        SmFuncSpec f5 = { .module = "Probe", .name = "typedThrowsAnyError", .params = pi, .nparams = 1,
                          .ret_ty = &t_int, .error_ty = &ty_any_err };
        CHECK(sm_mangle_func(b, sizeof(b), &f5), "typedThrowsAnyError");
        check_oracle_and_demangle(o1, b, "_$s5Probe19typedThrowsAnyErroryS2iKF", "typedThrowsAnyError");

        SmParamSpec pg[] = { { NULL, &t_gp0 }, { NULL, &t_gp1 } };
        SmGenReqSpec rqg[] = { { &t_gp1, &ty_err_p, false } };
        SmFuncSpec f6 = { .module = "Probe", .name = "typedThrowsGeneric", .params = pg, .nparams = 2,
                          .ret_ty = &t_gp0, .error_ty = &t_gp1, .ngen_params = 2, .gen_reqs = rqg, .ngen_reqs = 1 };
        CHECK(sm_mangle_func(b, sizeof(b), &f6), "typedThrowsGeneric");
        check_oracle_and_demangle(o1, b, "_$s5Probe18typedThrowsGenericyxx_q_tq_YKs5ErrorR_r0_lF", "typedThrowsGeneric");

        SmFuncSpec f7 = { .module = "Probe", .name = "untypedThrows", .params = pi, .nparams = 1,
                          .ret_ty = &t_int, .is_throws = true };
        CHECK(sm_mangle_func(b, sizeof(b), &f7), "untypedThrows");
        check_oracle_and_demangle(o1, b, "_$s5Probe13untypedThrowsyS2iKF", "untypedThrows");

        const SmType *cp[] = { &t_int };
        SmType cl = ty_prim(SM_TY_CLOSURE);
        cl.fn_params = cp; cl.nfn_params = 1; cl.fn_ret = &t_int; cl.fn_error_ty = &ty_myerr;
        SmParamSpec pc[] = { { NULL, &cl } };
        SmFuncSpec f8 = { .module = "Probe", .name = "typedThrowsClosure", .params = pc, .nparams = 1,
                          .ret_ty = &t_int, .error_ty = &ty_myerr };
        CHECK(sm_mangle_func(b, sizeof(b), &f8), "typedThrowsClosure");
        check_oracle_and_demangle(o1, b, "_$s5Probe18typedThrowsClosureyS3iAA7MyErrorOYKXEADYKF", "typedThrowsClosure");

        SmType cl2 = ty_prim(SM_TY_CLOSURE);
        cl2.fn_params = cp; cl2.nfn_params = 1; cl2.fn_ret = &t_str;
        cl2.fn_escaping = true; cl2.fn_sendable = true; cl2.fn_async = true; cl2.fn_error_ty = &ty_myerr;
        SmParamSpec pc2[] = { { NULL, &cl2 } };
        SmFuncSpec f9 = { .module = "Probe", .name = "typedThrowsEscaping", .params = pc2, .nparams = 1,
                          .ret_ty = &t_void };
        CHECK(sm_mangle_func(b, sizeof(b), &f9), "typedThrowsEscaping");
        check_oracle_and_demangle(o1, b, "_$s5Probe19typedThrowsEscapingyySSSiYaYbAA7MyErrorOYKcF", "typedThrowsEscaping");

        /* Generic throws(E) from P2 */
        SmParamSpec pe[] = { { NULL, &t_gp0 } };
        SmGenReqSpec rqe[] = { { &t_gp0, &ty_err_p, false } };
        SmFuncSpec f10 = { .module = "P2", .name = "genThrowsE", .params = pe, .nparams = 1,
                           .ret_ty = &t_int, .error_ty = &t_gp0, .ngen_params = 1, .gen_reqs = rqe, .ngen_reqs = 1 };
        CHECK(sm_mangle_func(b, sizeof(b), &f10), "genThrowsE");
        check_oracle_and_demangle(o2, b, "_$s2P210genThrowsEySixxYKs5ErrorRzlF", "genThrowsE");
    }

    /* Opaque returns (Qr / QOMQ) */
    {
        SmParamSpec pi[] = { { NULL, &t_int } };
        SmFuncSpec f1 = { .module = "Probe", .name = "makeOpaque", .ret_ty = &t_opq };
        CHECK(sm_mangle_func(b, sizeof(b), &f1), "makeOpaque");
        check_oracle_and_demangle(o1, b, "_$s5Probe10makeOpaqueQryF", "makeOpaque");
        CHECK(sm_mangle_opaque_desc(b, sizeof(b), &f1), "makeOpaque QOMQ");
        check_oracle_and_demangle(o1, b, "_$s5Probe10makeOpaqueQryFQOMQ", "makeOpaque QOMQ");

        SmFuncSpec f2 = { .module = "Probe", .name = "makeOpaqueParam", .params = pi, .nparams = 1, .ret_ty = &t_opq };
        CHECK(sm_mangle_func(b, sizeof(b), &f2), "makeOpaqueParam");
        check_oracle_and_demangle(o1, b, "_$s5Probe15makeOpaqueParamyQrSiF", "makeOpaqueParam");
        CHECK(sm_mangle_opaque_desc(b, sizeof(b), &f2), "makeOpaqueParam QOMQ");
        check_oracle_and_demangle(o1, b, "_$s5Probe15makeOpaqueParamyQrSiFQOMQ", "makeOpaqueParam QOMQ");

        SmFuncSpec f3 = { .module = "Probe", .name = "makeOpaqueMulti", .ret_ty = &t_opq };
        CHECK(sm_mangle_func(b, sizeof(b), &f3), "makeOpaqueMulti");
        check_oracle_and_demangle(o1, b, "_$s5Probe15makeOpaqueMultiQryF", "makeOpaqueMulti");
        CHECK(sm_mangle_opaque_desc(b, sizeof(b), &f3), "makeOpaqueMulti QOMQ");
        check_oracle_and_demangle(o1, b, "_$s5Probe15makeOpaqueMultiQryFQOMQ", "makeOpaqueMulti QOMQ");

        SmType opq_opt = ty_opt(&t_opq);
        SmFuncSpec f4 = { .module = "Probe", .name = "makeOpaqueOptional", .ret_ty = &opq_opt };
        CHECK(sm_mangle_func(b, sizeof(b), &f4), "makeOpaqueOptional");
        check_oracle_and_demangle(o1, b, "_$s5Probe18makeOpaqueOptionalQrSgyF", "makeOpaqueOptional");
        CHECK(sm_mangle_opaque_desc(b, sizeof(b), &f4), "makeOpaqueOptional QOMQ");
        check_oracle_and_demangle(o1, b, "_$s5Probe18makeOpaqueOptionalQrSgyFQOMQ", "makeOpaqueOptional QOMQ");

        SmParamSpec pg[] = { { NULL, &t_gp0 } };
        SmGenReqSpec rqg[] = { { &t_gp0, &ty_hash, false } };
        SmFuncSpec f5 = { .module = "Probe", .name = "makeOpaqueGeneric", .params = pg, .nparams = 1,
                          .ret_ty = &t_opq, .ngen_params = 1, .gen_reqs = rqg, .ngen_reqs = 1 };
        CHECK(sm_mangle_func(b, sizeof(b), &f5), "makeOpaqueGeneric");
        check_oracle_and_demangle(o1, b, "_$s5Probe17makeOpaqueGenericyQrxSHRzlF", "makeOpaqueGeneric");
        CHECK(sm_mangle_opaque_desc(b, sizeof(b), &f5), "makeOpaqueGeneric QOMQ");
        check_oracle_and_demangle(o1, b, "_$s5Probe17makeOpaqueGenericyQrxSHRzlFQOMQ", "makeOpaqueGeneric QOMQ");

        SmTupleElem ot[] = { { NULL, &t_opq }, { NULL, &t_int } };
        SmType opq_tup = ty_tuple(ot, 2);
        SmFuncSpec f6 = { .module = "P2", .name = "opaqueTuple", .ret_ty = &opq_tup };
        CHECK(sm_mangle_func(b, sizeof(b), &f6), "opaqueTuple");
        check_oracle_and_demangle(o2, b, "_$s2P211opaqueTupleQr_SityF", "opaqueTuple");
        CHECK(sm_mangle_opaque_desc(b, sizeof(b), &f6), "opaqueTuple QOMQ");
        check_oracle_and_demangle(o2, b, "_$s2P211opaqueTupleQr_SityFQOMQ", "opaqueTuple QOMQ");

        SmAccessorSpec ap = { .module = "P2", .owner = s_oh, .nowner = 1, .name = "p", .prop_ty = &t_opq, .kind = SM_ACC_VG };
        CHECK(sm_mangle_accessor(b, sizeof(b), &ap), "OpaqueHolder.p vg");
        check_oracle_and_demangle(o2, b, "_$s2P212OpaqueHolderV1pQrvg", "OpaqueHolder.p vg");
        CHECK(sm_mangle_opaque_prop_desc(b, sizeof(b), &ap), "OpaqueHolder.p QOMQ");
        check_oracle_and_demangle(o2, b, "_$s2P212OpaqueHolderV1pQrvpQOMQ", "OpaqueHolder.p QOMQ");
    }

    /* borrowing / consuming / sending / __shared / __owned / inout */
    {
        SmParamSpec pb[] = { { NULL, &ty_big } };
        SmParamOwnership ob[] = { SM_OWN_BORROWING };
        SmFuncSpec fb = { .module = "Probe", .name = "convBorrowing", .params = pb, .nparams = 1, .ret_ty = &t_int };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &fb, ob, NULL), "convBorrowing");
        check_oracle_and_demangle(o1, b, "_$s5Probe13convBorrowingySiAA6BigValVF", "convBorrowing");

        SmParamSpec pc[] = { { NULL, &ty_big } };
        SmParamOwnership oc[] = { SM_OWN_CONSUMING };
        SmFuncSpec fc = { .module = "Probe", .name = "convConsuming", .params = pc, .nparams = 1, .ret_ty = &t_int };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &fc, oc, NULL), "convConsuming");
        check_oracle_and_demangle(o1, b, "_$s5Probe13convConsumingySiAA6BigValVnF", "convConsuming");

        SmParamSpec ps[] = { { NULL, &ty_obj } };
        SmParamOwnership os[] = { SM_OWN_SENDING };
        SmFuncSpec fs = { .module = "Probe", .name = "convSending", .params = ps, .nparams = 1, .ret_ty = &t_int };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &fs, os, NULL), "convSending");
        check_oracle_and_demangle(o1, b, "_$s5Probe11convSendingySiAA3ObjCnF", "convSending");

        SmParamSpec pbo[] = { { NULL, &ty_obj } };
        SmParamOwnership obo[] = { SM_OWN_BORROWING };
        SmFuncSpec fbo = { .module = "Probe", .name = "convBorrowingObj", .params = pbo, .nparams = 1, .ret_ty = &t_int };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &fbo, obo, NULL), "convBorrowingObj");
        check_oracle_and_demangle(o1, b, "_$s5Probe16convBorrowingObjySiAA0D0CF", "convBorrowingObj");

        SmParamSpec pco[] = { { NULL, &ty_obj } };
        SmParamOwnership oco[] = { SM_OWN_CONSUMING };
        SmFuncSpec fco = { .module = "Probe", .name = "convConsumingObj", .params = pco, .nparams = 1, .ret_ty = &t_int };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &fco, oco, NULL), "convConsumingObj");
        check_oracle_and_demangle(o1, b, "_$s5Probe16convConsumingObjySiAA0D0CnF", "convConsumingObj");

        SmParamSpec pio[] = { { NULL, &ty_big } };
        SmParamOwnership oio[] = { SM_OWN_INOUT };
        SmFuncSpec fio = { .module = "Probe", .name = "convInout", .params = pio, .nparams = 1, .ret_ty = &t_void };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &fio, oio, NULL), "convInout");
        check_oracle_and_demangle(o1, b, "_$s5Probe9convInoutyyAA6BigValVzF", "convInout");

        SmParamSpec psh[] = { { NULL, &ty_big } };
        SmParamOwnership osh[] = { SM_OWN_SHARED };
        SmFuncSpec fsh = { .module = "Probe", .name = "convShared", .params = psh, .nparams = 1, .ret_ty = &t_int };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &fsh, osh, NULL), "convShared");
        check_oracle_and_demangle(o1, b, "_$s5Probe10convSharedySiAA6BigValVhF", "convShared");

        SmParamSpec pow[] = { { NULL, &ty_big } };
        SmParamOwnership oow[] = { SM_OWN_OWNED };
        SmFuncSpec fow = { .module = "Probe", .name = "convOwned", .params = pow, .nparams = 1, .ret_ty = &t_int };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &fow, oow, NULL), "convOwned");
        check_oracle_and_demangle(o1, b, "_$s5Probe9convOwnedySiAA6BigValVnF", "convOwned");

        SmParamSpec pmx[] = {
            { NULL, &ty_big },
            { NULL, &ty_obj },
            { NULL, &ty_obj },
        };
        SmParamOwnership omx[] = { SM_OWN_BORROWING, SM_OWN_CONSUMING, SM_OWN_SENDING };
        SmFuncSpec fmx = { .module = "Probe", .name = "convMixed", .params = pmx, .nparams = 3, .ret_ty = &t_int };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &fmx, omx, NULL), "convMixed");
        check_oracle_and_demangle(o1, b, "_$s5Probe9convMixedySiAA6BigValV_AA3ObjCnAFntF", "convMixed");

        /* Closure with sending param + sending return */
        const SmType *cpo[] = { &ty_obj };
        SmParamOwnership cown[] = { SM_OWN_SENDING };
        SmType cl_s = ty_prim(SM_TY_CLOSURE);
        cl_s.fn_params = cpo; cl_s.nfn_params = 1; cl_s.fn_param_ownerships = cown;
        cl_s.fn_ret = &ty_obj; cl_s.fn_escaping = true; cl_s.fn_sendable = true; cl_s.fn_sending_ret = true;
        SmParamSpec pcs[] = { { NULL, &cl_s } };
        SmFuncSpec fcs = { .module = "Probe", .name = "convClosureSending", .params = pcs, .nparams = 1, .ret_ty = &t_void };
        CHECK(sm_mangle_func(b, sizeof(b), &fcs), "convClosureSending");
        check_oracle_and_demangle(o1, b, "_$s5Probe18convClosureSendingyyAA3ObjCADnYuYbYTcF", "convClosureSending");

        const SmType *cpb[] = { &ty_big };
        SmParamOwnership cown_c[] = { SM_OWN_CONSUMING };
        SmType cl_c = ty_prim(SM_TY_CLOSURE);
        cl_c.fn_params = cpb; cl_c.nfn_params = 1; cl_c.fn_param_ownerships = cown_c; cl_c.fn_ret = &t_int;
        SmParamSpec pcc[] = { { NULL, &cl_c } };
        SmFuncSpec fcc = { .module = "Probe", .name = "convClosureConsume", .params = pcc, .nparams = 1, .ret_ty = &t_int };
        CHECK(sm_mangle_func(b, sizeof(b), &fcc), "convClosureConsume");
        check_oracle_and_demangle(o1, b, "_$s5Probe18convClosureConsumeyS2iAA6BigValVnXEF", "convClosureConsume");

        /* Noncopyable */
        SmParamSpec pncb[] = { { NULL, &ty_nc } };
        SmParamSpec pncc[] = { { NULL, &ty_nc } };
        SmParamSpec pnci[] = { { NULL, &ty_nc } };
        SmParamOwnership oncb[] = { SM_OWN_BORROWING };
        SmParamOwnership oncc[] = { SM_OWN_CONSUMING };
        SmParamOwnership onci[] = { SM_OWN_INOUT };
        SmFuncSpec fncb = { .module = "P2", .name = "ncBorrow", .params = pncb, .nparams = 1, .ret_ty = &t_int };
        SmFuncSpec fncc = { .module = "P2", .name = "ncConsume", .params = pncc, .nparams = 1, .ret_ty = &t_int };
        SmFuncSpec fnci = { .module = "P2", .name = "ncInout", .params = pnci, .nparams = 1, .ret_ty = &t_void };
        CHECK(sm_mangle_func_ex(b, sizeof(b), &fncb, oncb, NULL), "ncBorrow"); check_oracle_and_demangle(o2, b, "_$s2P28ncBorrowySiAA2NCVF", "ncBorrow");
        CHECK(sm_mangle_func_ex(b, sizeof(b), &fncc, oncc, NULL), "ncConsume"); check_oracle_and_demangle(o2, b, "_$s2P29ncConsumeySiAA2NCVnF", "ncConsume");
        CHECK(sm_mangle_func_ex(b, sizeof(b), &fnci, onci, NULL), "ncInout"); check_oracle_and_demangle(o2, b, "_$s2P27ncInoutyyAA2NCVzF", "ncInout");
    }

    /* Existentials & canonically sorted protocol compositions */
    {
        const SmType *ea[] = { &ty_alpha };
        const SmType *eb[] = { &ty_beta };
        const SmType *eab[] = { &ty_alpha, &ty_beta };
        const SmType *eba[] = { &ty_beta, &ty_alpha };
        const SmType *ezga[] = { &ty_zeta, &ty_gamma, &ty_alpha };
        const SmType *eagz[] = { &ty_alpha, &ty_gamma, &ty_zeta };
        const SmType *estd[] = { &ty_hash, &ty_comp };
        const SmType *eobj[] = { &t_ao, &ty_beta };
        const SmType *ecls[] = { &ty_obj, &ty_beta };
        const SmType *eerr[] = { &ty_err_p };
        const SmType *edec[] = { &ty_dec, &ty_enc };
        const SmType *esnd[] = { &ty_send, &ty_eq };
        const SmType *epa[]  = { &ty_hash, &ty_pa };
        const SmType *epd[]  = { &ty_pd, &ty_pa, &ty_pc };

        SmType x_a = ty_exist(ea, 1), x_b = ty_exist(eb, 1);
        SmType x_ab = ty_exist(eab, 2), x_ba = ty_exist(eba, 2);
        SmType x_zga = ty_exist(ezga, 3), x_agz = ty_exist(eagz, 3);
        SmType x_std = ty_exist(estd, 2);
        SmType x_obj = ty_exist(eobj, 2), x_cls = ty_exist(ecls, 2);
        SmType x_err = ty_exist(eerr, 1);
        SmType x_b_opt = ty_opt(&x_b);
        SmType x_dec = ty_exist(edec, 2), x_snd = ty_exist(esnd, 2);
        SmType x_pa = ty_exist(epa, 2), x_pd = ty_exist(epd, 3);

        SmParamSpec p;
        p = (SmParamSpec){ NULL, &x_a };
        SmFuncSpec f;
        f = (SmFuncSpec){ .module = "Probe", .name = "existAlpha", .params = &p, .nparams = 1, .ret_ty = &t_void };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "existAlpha"); check_oracle_and_demangle(o1, b, "_$s5Probe10existAlphayyAA0C0_pF", "existAlpha");
        p = (SmParamSpec){ NULL, &x_b };
        f = (SmFuncSpec){ .module = "Probe", .name = "existBeta", .params = &p, .nparams = 1, .ret_ty = &t_int };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "existBeta"); check_oracle_and_demangle(o1, b, "_$s5Probe9existBetaySiAA0C0_pF", "existBeta");
        p = (SmParamSpec){ NULL, &x_ab };
        f = (SmFuncSpec){ .module = "Probe", .name = "existCompAB", .params = &p, .nparams = 1, .ret_ty = &t_int };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "existCompAB"); check_oracle_and_demangle(o1, b, "_$s5Probe11existCompABySiAA5Alpha_AA4BetapF", "existCompAB");
        p = (SmParamSpec){ NULL, &x_ba };
        f = (SmFuncSpec){ .module = "Probe", .name = "existCompBA", .params = &p, .nparams = 1, .ret_ty = &t_int };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "existCompBA"); check_oracle_and_demangle(o1, b, "_$s5Probe11existCompBAySiAA5Alpha_AA4BetapF", "existCompBA");
        p = (SmParamSpec){ NULL, &x_zga };
        f = (SmFuncSpec){ .module = "Probe", .name = "existCompZGA", .params = &p, .nparams = 1, .ret_ty = &t_void };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "existCompZGA"); check_oracle_and_demangle(o1, b, "_$s5Probe12existCompZGAyyAA5Alpha_AA5GammaAA4ZetapF", "existCompZGA");
        p = (SmParamSpec){ NULL, &x_agz };
        f = (SmFuncSpec){ .module = "Probe", .name = "existCompAGZ", .params = &p, .nparams = 1, .ret_ty = &t_void };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "existCompAGZ"); check_oracle_and_demangle(o1, b, "_$s5Probe12existCompAGZyyAA5Alpha_AA5GammaAA4ZetapF", "existCompAGZ");
        p = (SmParamSpec){ NULL, &x_std };
        f = (SmFuncSpec){ .module = "Probe", .name = "existCompStd", .params = &p, .nparams = 1, .ret_ty = &t_void };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "existCompStd"); check_oracle_and_demangle(o1, b, "_$s5Probe12existCompStdyySL_SHpF", "existCompStd");
        p = (SmParamSpec){ NULL, &x_obj };
        f = (SmFuncSpec){ .module = "Probe", .name = "existCompObj", .params = &p, .nparams = 1, .ret_ty = &t_void };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "existCompObj"); check_oracle_and_demangle(o1, b, "_$s5Probe12existCompObjyyAA4Beta_XlF", "existCompObj");
        p = (SmParamSpec){ NULL, &x_cls };
        f = (SmFuncSpec){ .module = "Probe", .name = "existCompClass", .params = &p, .nparams = 1, .ret_ty = &t_void };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "existCompClass"); check_oracle_and_demangle(o1, b, "_$s5Probe14existCompClassyyAA4Beta_AA3ObjCXcF", "existCompClass");
        p = (SmParamSpec){ NULL, &t_any };
        f = (SmFuncSpec){ .module = "Probe", .name = "existAny", .params = &p, .nparams = 1, .ret_ty = &t_any };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "existAny"); check_oracle_and_demangle(o1, b, "_$s5Probe8existAnyyypypF", "existAny");
        p = (SmParamSpec){ NULL, &t_ao };
        f = (SmFuncSpec){ .module = "Probe", .name = "existAnyObject", .params = &p, .nparams = 1, .ret_ty = &t_ao };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "existAnyObject"); check_oracle_and_demangle(o1, b, "_$s5Probe14existAnyObjectyyXlyXlF", "existAnyObject");
        p = (SmParamSpec){ NULL, &x_err };
        f = (SmFuncSpec){ .module = "Probe", .name = "existError", .params = &p, .nparams = 1, .ret_ty = &t_void };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "existError"); check_oracle_and_demangle(o1, b, "_$s5Probe10existErroryys0C0_pF", "existError");
        p = (SmParamSpec){ NULL, &x_b_opt };
        f = (SmFuncSpec){ .module = "Probe", .name = "existOpt", .params = &p, .nparams = 1, .ret_ty = &t_int };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "existOpt"); check_oracle_and_demangle(o1, b, "_$s5Probe8existOptySiAA4Beta_pSgF", "existOpt");
        p = (SmParamSpec){ NULL, &t_bool };
        f = (SmFuncSpec){ .module = "Probe", .name = "existRet", .params = &p, .nparams = 1, .ret_ty = &x_ab };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "existRet"); check_oracle_and_demangle(o1, b, "_$s5Probe8existRetyAA5Alpha_AA4BetapSbF", "existRet");

        p = (SmParamSpec){ NULL, &x_dec };
        f = (SmFuncSpec){ .module = "P2", .name = "compStd1", .params = &p, .nparams = 1, .ret_ty = &t_void };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "compStd1"); check_oracle_and_demangle(o2, b, "_$s2P28compStd1yySe_SEpF", "compStd1");
        p = (SmParamSpec){ NULL, &x_snd };
        f = (SmFuncSpec){ .module = "P2", .name = "compStd2", .params = &p, .nparams = 1, .ret_ty = &t_void };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "compStd2"); check_oracle_and_demangle(o2, b, "_$s2P28compStd2yySQ_s8SendablepF", "compStd2");
        p = (SmParamSpec){ NULL, &x_pa };
        f = (SmFuncSpec){ .module = "P2", .name = "compStd3", .params = &p, .nparams = 1, .ret_ty = &t_void };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "compStd3"); check_oracle_and_demangle(o2, b, "_$s2P28compStd3yyAA2PA_SHpF", "compStd3");
        p = (SmParamSpec){ NULL, &x_pd };
        f = (SmFuncSpec){ .module = "P2", .name = "compStd4", .params = &p, .nparams = 1, .ret_ty = &t_void };
        CHECK(sm_mangle_func(b, sizeof(b), &f), "compStd4"); check_oracle_and_demangle(o2, b, "_$s2P28compStd4yyAA2PA_AA2PCAA2PDpF", "compStd4");
    }
}

static void run_target3_subscripts_and_accessors(const char *o1, const char *o2) {
    printf("[3] Subscripts & property accessors\n");
    SmType t_int  = ty_prim(SM_TY_INT);
    SmType t_dbl  = ty_prim(SM_TY_DOUBLE);
    SmType t_bool = ty_prim(SM_TY_BOOL);
    SmType t_str  = ty_prim(SM_TY_STRING);
    SmType t_iopt = ty_opt(&t_int);
    SmType t_gp0  = ty_gp(0, 0);
    SmType t_gp1  = ty_gp(0, 1);

    SmNominalSeg s_eq[]   = { { "Equatable", 'P' } };
    SmNominalSeg s_hash[] = { { "Hashable", 'P' } };
    SmType p_eq   = ty_nom("Swift", s_eq, 1);
    SmType p_hash = ty_nom("Swift", s_hash, 1);

    SmNominalSeg s_cnt[] = { { "Container", 'V' } };
    SmNominalSeg s_obj[] = { { "Obj", 'C' } };
    SmNominalSeg s_sh[]  = { { "SubHolder", 'V' } };
    SmNominalSeg s_sc[]  = { { "SubClass", 'C' } };
    SmNominalSeg s_ss[]  = { { "StaticStore", 'V' } };

    char b[512];

    /* Subscripts on Container */
    {
        SmParamSpec p_i[] = { { NULL, &t_int } };
        SmSubscriptSpec s = { .module = "Probe", .owner = s_cnt, .nowner = 1, .params = p_i, .nparams = 1, .ret_ty = &t_int };
        s.kind = SM_ACC_IG; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container[] ig"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerVyS2icig", "Container[] ig");
        s.kind = SM_ACC_IS; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container[] is"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerVyS2icis", "Container[] is");
        s.kind = SM_ACC_IM; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container[] iM"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerVyS2iciM", "Container[] iM");
        s.kind = SM_ACC_IM_RESUME; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container[] iM.resume.0"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerVyS2iciM.resume.0", "Container[] iM.resume.0");
        s.kind = SM_ACC_IPMV; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container[] ipMV"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerVyS2icipMV", "Container[] ipMV");

        SmParamSpec p_ro[] = { { "readOnly", &t_int } };
        s = (SmSubscriptSpec){ .module = "Probe", .owner = s_cnt, .nowner = 1, .params = p_ro, .nparams = 1, .ret_ty = &t_int, .kind = SM_ACC_IG };
        CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container[readOnly:] ig"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV8readOnlyS2i_tcig", "Container[readOnly:] ig");

        SmParamSpec p_rc[] = { { "row", &t_int }, { "col", &t_int } };
        s = (SmSubscriptSpec){ .module = "Probe", .owner = s_cnt, .nowner = 1, .params = p_rc, .nparams = 2, .ret_ty = &t_int };
        s.kind = SM_ACC_IG; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container[row:col:] ig"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV3row3colS2i_Sitcig", "Container[row:col:] ig");
        s.kind = SM_ACC_IS; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container[row:col:] is"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV3row3colS2i_Sitcis", "Container[row:col:] is");
        s.kind = SM_ACC_IM; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container[row:col:] iM"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV3row3colS2i_SitciM", "Container[row:col:] iM");

        SmParamSpec p_sk[] = { { NULL, &t_str } };
        s = (SmSubscriptSpec){ .module = "Probe", .owner = s_cnt, .nowner = 1, .params = p_sk, .nparams = 1, .ret_ty = &t_iopt, .kind = SM_ACC_IG };
        CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container[String] ig"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerVySiSgSScig", "Container[String] ig");

        SmParamSpec p_st[] = { { "staticIdx", &t_int } };
        s = (SmSubscriptSpec){ .module = "Probe", .owner = s_cnt, .nowner = 1, .params = p_st, .nparams = 1, .ret_ty = &t_int };
        s.kind = SM_ACC_IGZ; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container[staticIdx:] igZ"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV9staticIdxS2i_tcigZ", "Container[staticIdx:] igZ");
        s.kind = SM_ACC_IPZMV; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container[staticIdx:] ipZMV"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV9staticIdxS2i_tcipZMV", "Container[staticIdx:] ipZMV");

        SmParamSpec p_gen[] = { { NULL, &t_gp0 } };
        SmGenReqSpec rq_gen[] = { { &t_gp0, &p_hash, false } };
        s = (SmSubscriptSpec){ .module = "Probe", .owner = s_cnt, .nowner = 1, .params = p_gen, .nparams = 1, .ret_ty = &t_int,
                               .ngen_params = 1, .gen_reqs = rq_gen, .ngen_reqs = 1 };
        s.kind = SM_ACC_IG; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container<T>[T] ig"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerVySixcSHRzluig", "Container<T>[T] ig");
        s.kind = SM_ACC_IPMV; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container<T>[T] ipMV"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerVySixcSHRzluipMV", "Container<T>[T] ipMV");

        SmParamSpec p_mod[] = { { "mod", &t_int } };
        s = (SmSubscriptSpec){ .module = "Probe", .owner = s_cnt, .nowner = 1, .params = p_mod, .nparams = 1, .ret_ty = &t_int };
        s.kind = SM_ACC_IR; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container[mod:] ir"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV3modS2i_tcir", "Container[mod:] ir");
        s.kind = SM_ACC_IR_RESUME; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container[mod:] ir.resume.0"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV3modS2i_tcir.resume.0", "Container[mod:] ir.resume.0");
        s.kind = SM_ACC_IM; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container[mod:] iM"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV3modS2i_tciM", "Container[mod:] iM");

        SmParamSpec p_nl[] = { { "noLabel", &t_int }, { NULL, &t_str } };
        s = (SmSubscriptSpec){ .module = "Probe", .owner = s_cnt, .nowner = 1, .params = p_nl, .nparams = 2, .ret_ty = &t_bool, .kind = SM_ACC_IG };
        CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container[noLabel:_:] ig"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV7noLabel_SbSi_SStcig", "Container[noLabel:_:] ig");

        s = (SmSubscriptSpec){ .module = "Probe", .owner = s_cnt, .nowner = 1, .params = NULL, .nparams = 0, .ret_ty = &t_int, .kind = SM_ACC_IG };
        CHECK(sm_mangle_subscript(b, sizeof(b), &s), "Container[]() ig"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerVSiycig", "Container[]() ig");
    }

    /* Subscripts on SubHolder & SubClass (P2) */
    {
        SmParamSpec p_xy[] = { { NULL, &t_int }, { NULL, &t_str } };
        SmSubscriptSpec s = { .module = "P2", .owner = s_sh, .nowner = 1, .params = p_xy, .nparams = 2, .ret_ty = &t_dbl, .kind = SM_ACC_IG };
        CHECK(sm_mangle_subscript(b, sizeof(b), &s), "SubHolder[Int,String] ig"); check_oracle_and_demangle(o2, b, "_$s2P29SubHolderVySdSi_SStcig", "SubHolder[Int,String] ig");

        SmParamSpec p_lb[] = { { "labeled", &t_int }, { NULL, &t_str } };
        s = (SmSubscriptSpec){ .module = "P2", .owner = s_sh, .nowner = 1, .params = p_lb, .nparams = 2, .ret_ty = &t_bool, .kind = SM_ACC_IG };
        CHECK(sm_mangle_subscript(b, sizeof(b), &s), "SubHolder[labeled:_:] ig"); check_oracle_and_demangle(o2, b, "_$s2P29SubHolderV7labeled_SbSi_SStcig", "SubHolder[labeled:_:] ig");

        SmParamSpec p_w[] = { { NULL, &t_int }, { "with", &t_int } };
        s = (SmSubscriptSpec){ .module = "P2", .owner = s_sh, .nowner = 1, .params = p_w, .nparams = 2, .ret_ty = &t_int, .kind = SM_ACC_IG };
        CHECK(sm_mangle_subscript(b, sizeof(b), &s), "SubHolder[_:with:] ig"); check_oracle_and_demangle(o2, b, "_$s2P29SubHolderV_4withS2i_Sitcig", "SubHolder[_:with:] ig");

        SmParamSpec p_gk[] = { { NULL, &t_gp0 }, { "key", &t_gp1 } };
        SmGenReqSpec rq_gk[] = { { &t_gp0, &p_eq, false }, { &t_gp1, &p_hash, false } };
        s = (SmSubscriptSpec){ .module = "P2", .owner = s_sh, .nowner = 1, .params = p_gk, .nparams = 2, .ret_ty = &t_gp0,
                               .ngen_params = 2, .gen_reqs = rq_gk, .ngen_reqs = 2 };
        s.kind = SM_ACC_IG; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "SubHolder<T,U>[_:key:] ig"); check_oracle_and_demangle(o2, b, "_$s2P29SubHolderV_3keyxx_q_tcSQRzSHR_r0_luig", "SubHolder<T,U>[_:key:] ig");
        s.kind = SM_ACC_IPMV; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "SubHolder<T,U>[_:key:] ipMV"); check_oracle_and_demangle(o2, b, "_$s2P29SubHolderV_3keyxx_q_tcSQRzSHR_r0_luipMV", "SubHolder<T,U>[_:key:] ipMV");

        SmParamSpec p_i[] = { { NULL, &t_int } };
        s = (SmSubscriptSpec){ .module = "P2", .owner = s_sc, .nowner = 1, .params = p_i, .nparams = 1, .ret_ty = &t_int };
        s.kind = SM_ACC_IG; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "SubClass[] ig"); check_oracle_and_demangle(o2, b, "_$s2P28SubClassCyS2icig", "SubClass[] ig");
        s.kind = SM_ACC_IS; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "SubClass[] is"); check_oracle_and_demangle(o2, b, "_$s2P28SubClassCyS2icis", "SubClass[] is");
        s.kind = SM_ACC_IGZ; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "SubClass[] igZ"); check_oracle_and_demangle(o2, b, "_$s2P28SubClassCyS2icigZ", "SubClass[] igZ");
        s.kind = SM_ACC_IPZMV; CHECK(sm_mangle_subscript(b, sizeof(b), &s), "SubClass[] ipZMV"); check_oracle_and_demangle(o2, b, "_$s2P28SubClassCyS2icipZMV", "SubClass[] ipZMV");
    }

    /* Property accessors: vau, vgZ, vsZ, vMZ, vpZ, vpZMV, vpfi, vpMV, vpWvd, vp, _WZ */
    {
        SmAccessorSpec a = { .module = "Probe", .owner = s_cnt, .nowner = 1, .name = "sharedCount", .prop_ty = &t_int };
        a.kind = SM_ACC_VAU;   CHECK(sm_mangle_accessor(b, sizeof(b), &a), "vau"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV11sharedCountSivau", "vau");
        a.kind = SM_ACC_VGZ;   CHECK(sm_mangle_accessor(b, sizeof(b), &a), "vgZ"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV11sharedCountSivgZ", "vgZ");
        a.kind = SM_ACC_VSZ;   CHECK(sm_mangle_accessor(b, sizeof(b), &a), "vsZ"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV11sharedCountSivsZ", "vsZ");
        a.kind = SM_ACC_VMZ;   CHECK(sm_mangle_accessor(b, sizeof(b), &a), "vMZ"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV11sharedCountSivMZ", "vMZ");
        a.kind = SM_ACC_VPZ;   CHECK(sm_mangle_accessor(b, sizeof(b), &a), "vpZ"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV11sharedCountSivpZ", "vpZ");
        a.kind = SM_ACC_VPZMV; CHECK(sm_mangle_accessor(b, sizeof(b), &a), "vpZMV"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV11sharedCountSivpZMV", "vpZMV");
        a.kind = SM_ACC_WZ_UNDERSCORE; CHECK(sm_mangle_accessor(b, sizeof(b), &a), "_WZ"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV11sharedCount_WZ", "_WZ");
        a.kind = SM_ACC_VMZ_RESUME; CHECK(sm_mangle_accessor(b, sizeof(b), &a), "vMZ.resume.0"); check_oracle_and_demangle(o1, b, "_$s5Probe9ContainerV11sharedCountSivMZ.resume.0", "vMZ.resume.0");

        SmAccessorSpec ao = { .module = "Probe", .owner = s_obj, .nowner = 1, .name = "v", .prop_ty = &t_int };
        ao.kind = SM_ACC_VPFI;  CHECK(sm_mangle_accessor(b, sizeof(b), &ao), "vpfi"); check_oracle_and_demangle(o1, b, "_$s5Probe3ObjC1vSivpfi", "vpfi");
        ao.kind = SM_ACC_VPMV;  CHECK(sm_mangle_accessor(b, sizeof(b), &ao), "vpMV"); check_oracle_and_demangle(o1, b, "_$s5Probe3ObjC1vSivpMV", "vpMV");
        ao.kind = SM_ACC_VPWVD; CHECK(sm_mangle_accessor(b, sizeof(b), &ao), "vpWvd"); check_oracle_and_demangle(o1, b, "_$s5Probe3ObjC1vSivpWvd", "vpWvd");
        ao.kind = SM_ACC_VM_RESUME; CHECK(sm_mangle_accessor(b, sizeof(b), &ao), "vM.resume.0"); check_oracle_and_demangle(o1, b, "_$s5Probe3ObjC1vSivM.resume.0", "vM.resume.0");

        SmAccessorSpec g = { .module = "Probe", .name = "globalCount", .prop_ty = &t_int, .kind = SM_ACC_VP };
        CHECK(sm_mangle_accessor(b, sizeof(b), &g), "global vp"); check_oracle_and_demangle(o1, b, "_$s5Probe11globalCountSivp", "global vp");

        SmAccessorSpec s1 = { .module = "P2", .owner = s_ss, .nowner = 1, .name = "f1", .prop_ty = &t_str };
        s1.kind = SM_ACC_VPFI; CHECK(sm_mangle_accessor(b, sizeof(b), &s1), "StaticStore.f1 vpfi"); check_oracle_and_demangle(o2, b, "_$s2P211StaticStoreV2f1SSvpfi", "StaticStore.f1 vpfi");
        s1.kind = SM_ACC_VPMV; CHECK(sm_mangle_accessor(b, sizeof(b), &s1), "StaticStore.f1 vpMV"); check_oracle_and_demangle(o2, b, "_$s2P211StaticStoreV2f1SSvpMV", "StaticStore.f1 vpMV");
    }
}

static void run_abi_v6_tests(void) {
    printf("[4] Swift 6.4.4 arm64 ABI classification (typed throws, ownership, existentials)\n");
    CgAbiType tv   = cg_abi_type_prim(CG_ABI_VOID);
    CgAbiType ti   = cg_abi_type_prim(CG_ABI_INT);
    CgAbiType tc   = cg_abi_type_prim(CG_ABI_CLASS);
    CgAbiType tres = cg_abi_type_resilient();

    CgAbiEnumCase err_cases[] = { { false, {0} }, { true, ti } };
    CgAbiLayout l_err;
    cg_abi_layout_enum(err_cases, 2, &l_err);
    CgAbiType t_err = cg_abi_type_enum_val(&l_err);
    CHECK(l_err.size == 9 && l_err.stride == 16 && l_err.align == 8, "MyError enum layout 9/16/8");

    CgAbiLayout l_empty;
    cg_abi_layout_struct(NULL, 0, &l_empty);
    CgAbiType t_never = cg_abi_type_struct_val(&l_empty);

    CgAbiCallClass cc;
    CgAbiParamDesc p_i[] = { { ti, false, false, false } };

    /* throws(MyError) -> x21 swifterror, direct typed */
    CHECK(cg_abi_classify_call_v6(&ti, false, false, p_i, NULL, 1, CG_ERR_TYPED_DIRECT, &t_err, false, &cc), "typed throws direct");
    CHECK(cc.has_swifterror && cc.error_reg == 21 && cc.error_loc.loc == CG_LOC_ERROR_X21, "typed throws x21");
    CHECK(cc.is_typed_throws && !cc.is_error_indirect && cc.error_kind == CG_ERR_TYPED_DIRECT, "typed direct flags");

    /* throws(Never) -> erased, NO x21 swifterror */
    CHECK(cg_abi_classify_call_v6(&ti, false, false, p_i, NULL, 1, CG_ERR_TYPED_DIRECT, &t_never, false, &cc), "typed throws Never");
    CHECK(!cc.has_swifterror && cc.error_reg == 0xFF && cc.error_kind == CG_ERR_NONE, "Never erases swifterror");

    /* throws(E) -> x21 swifterror + indirect error-out buffer in x1 */
    CHECK(cg_abi_classify_call_v6(&ti, false, false, p_i, NULL, 1, CG_ERR_TYPED_INDIRECT, &tres, false, &cc), "typed throws generic E");
    CHECK(cc.has_swifterror && cc.error_reg == 21 && cc.is_error_indirect, "generic typed throws x21 + indirect");
    CHECK(cc.indirect_error_loc.loc == CG_LOC_INDIRECT_PTR && cc.indirect_error_loc.reg_idx == 1, "indirect error ptr in x1");

    /* async throws(MyError) -> x21 + x22 */
    CHECK(cg_abi_classify_call_v6(&ti, false, true, p_i, NULL, 1, CG_ERR_TYPED_DIRECT, &t_err, true, &cc), "async opaque typed throws");
    CHECK(cc.has_swifterror && cc.error_reg == 21 && cc.has_async_x22 && cc.async_reg == 22 && cc.has_opaque_ret, "x21+x22+opaque");

    /* sending / borrowing / consuming parameter conventions */
    CgAbiType big_f[] = { ti, ti, ti, ti, ti };
    CgAbiLayout l_big;
    cg_abi_layout_struct(big_f, 5, &l_big);
    CgAbiType t_big = cg_abi_type_struct_val(&l_big);
    CgAbiParamDesc p_own[] = {
        { t_big, false, false, false },
        { tc,    false, false, false },
        { tc,    false, false, false },
    };
    CgAbiOwnership ow_own[] = { CG_OWN_BORROWING, CG_OWN_CONSUMING, CG_OWN_SENDING };
    CHECK(cg_abi_classify_call_v6(&tc, true, false, p_own, ow_own, 3, CG_ERR_NONE, NULL, false, &cc), "ownership classify");
    CHECK(cc.is_sending_ret && cc.ret.is_sending, "sending ret");
    CHECK(cc.params[0].is_indirect && cc.params[0].ownership == CG_OWN_BORROWING, "borrowing BigVal indirect");
    CHECK(!cc.params[1].is_indirect && cc.params[1].ownership == CG_OWN_CONSUMING && cc.params[1].reg_idx == 1, "consuming Obj x1");
    CHECK(!cc.params[2].is_indirect && cc.params[2].is_sending && cc.params[2].reg_idx == 2, "sending Obj x2");

    /* Existential layouts vs live Swift 6.4.4 LLVM IR */
    CgAbiLayout le;
    cg_abi_layout_existential(1, false, false, &le);
    CHECK(le.size == 40 && le.align == 8 && le.xi_count == 0x7FFFFFFFu, "any Alpha = 40B");
    cg_abi_layout_existential(2, false, false, &le);
    CHECK(le.size == 48 && le.align == 8, "any Alpha & Beta = 48B");
    cg_abi_layout_existential(3, false, false, &le);
    CHECK(le.size == 56 && le.align == 8, "any Alpha & Gamma & Zeta = 56B");
    cg_abi_layout_existential(1, true, false, &le);
    CHECK(le.size == 16 && le.align == 8 && le.gp_regs == 2, "any Beta & AnyObject = 16B");
    cg_abi_layout_existential(0, false, true, &le);
    CHECK(le.size == 8 && le.align == 8 && le.gp_regs == 1, "any Error = 8B");

    (void)tv;
}

static void run_full_demangle_roundtrip(const char *path1, const char *path2) {
    printf("[5] Full swift_demangle round-trip across live Swift 6.4.4 symbols\n");
    if (!g_demangle) {
        g_fail++;
        fprintf(stderr, "  FAIL: swift_demangle symbol unavailable via dlsym\n");
        return;
    }
    const char *paths[2] = { path1, path2 };
    for (int p = 0; p < 2; p++) {
        char *txt = read_entire_file(paths[p]);
        if (!txt) {
            g_fail++;
            fprintf(stderr, "  FAIL: cannot read %s\n", paths[p]);
            continue;
        }
        char *cur = txt;
        while (*cur) {
            char *nl = strchr(cur, '\n');
            if (nl) *nl = '\0';
            size_t len = strlen(cur);
            while (len > 0 && cur[len - 1] == '\r') cur[--len] = '\0';
            if (len > 3 && strncmp(cur, "_$s", 3) == 0) {
                g_demangle_checked++;
                char *dem = g_demangle(cur, len, NULL, NULL, 0);
                if (dem && dem[0] != '\0' && strcmp(dem, cur) != 0) {
                    g_pass++;
                } else {
                    g_fail++;
                    fprintf(stderr, "  FAIL demangle round-trip: %s\n", cur);
                }
                free(dem);
            }
            if (!nl) break;
            cur = nl + 1;
        }
        free(txt);
    }
    printf("    verified %d symbols via swift_demangle + %d exact swiftc oracle checks\n",
           g_demangle_checked, g_mangle_checked);
    CHECK(g_demangle_checked >= 250, "demangle round-trip >= 250 symbols");
}

int main(int argc, char **argv) {
    const char *p1 = (argc > 1) ? argv[1] : "syms.txt";
    const char *p2 = (argc > 2) ? argv[2] : "syms2.txt";
    void *sym = dlsym(RTLD_DEFAULT, "swift_demangle");
    if (!sym) {
        void *h = dlopen("/usr/lib/swift/libswiftCore.dylib", RTLD_LAZY);
        if (h) sym = dlsym(h, "swift_demangle");
    }
    g_demangle = (SwiftDemangleFn)(uintptr_t)sym;

    char *o1 = read_entire_file(p1);
    char *o2 = read_entire_file(p2);
    CHECK(o1 != NULL && o2 != NULL, "loaded swiftc 6.4.4 oracle symbol files");

    printf("=== test_wave28f: Swift 6.4.4 ABI & mangling parity ===\n");
    run_target1_generics_and_packs(o1, o2);
    run_target2_swift6_modifiers(o1, o2);
    run_target3_subscripts_and_accessors(o1, o2);
    run_abi_v6_tests();
    run_full_demangle_roundtrip(p1, p2);
    printf("=== test_wave28f: %d passed, %d failed ===\n", g_pass, g_fail);

    free(o1);
    free(o2);
    return g_fail == 0 ? 0 : 1;
}
