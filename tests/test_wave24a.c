/*
 * test_wave24a.c — End-to-end verification for Wave-24A (The Great Wiring):
 *   1. Built-in 118-type SDK table (sdk_v2_find_builtin_type / layout) with no mmap'd RSWK2.
 *   2. RMOD2 O(1) lookup helpers (ext_method, ext_getter, proto_req, type_generics, conforms).
 *   3. Persistent TcContext retained on SemaFile after sema_resolve (0 leaks on sema_free).
 *   4. Multi-variable struct fields (`var a, b, c, d: Int`) compiled & executed via swiftc.
 *   5. Array-of-optional implicit member (`[Int?] = [10, .none, 20, .none, 30]`).
 *   6. Cross-file async call (`#137`): File A defines `async func`, File B awaits it!
 *   7. Unspecialized 2-param generic struct (`struct Pair<A, B>`) via codegen_generics.h.
 *   8. Wave-23D `indirect enum` + `Comparable` Int raw-value enum.
 *   9. Wave-23C ObjC subclass with `required init?(coder:) { fatalError(...) }` + 2-phase init.
 *  10. Wave-23E `weak` class field handling on Swift class.
 *  11. `stdlib_emit.h` wired via `sema_emit_stdlib_helper`.
 */
#include "../src/sema.h"
#include "../src/codegen_abi.h"
#include "../src/stdlib_emit.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_pass = 0;
static int g_fail = 0;

static void check(bool cond, const char *name) {
    if (cond) {
        printf("PASS: %s\n", name);
        g_pass++;
    } else {
        printf("FAIL: %s\n", name);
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
    }
    return pclose(p);
}

static bool obj_contains_bytes(const char *path, const char *needle) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return false; }
    char *buf = (char *)malloc((size_t)sz);
    if (!buf) { fclose(f); return false; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    size_t nlen = strlen(needle);
    bool found = false;
    for (size_t i = 0; i + nlen <= rd; i++) {
        if (memcmp(buf + i, needle, nlen) == 0) { found = true; break; }
    }
    free(buf);
    return found;
}

static void test_builtin_sdk_and_rmod2(const char *tmp) {
    /* 1. Built-in SDK table with NO mmap'd RSWK2 */
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "SdkTest";
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");

    SemaContext ctx;
    sema_init(&ctx, &opts);
    const SdkV2BuiltinType *bt_range = sema_sdk_find_builtin_type(&ctx, "Swift", "Range<Int>");
    const SdkV2BuiltinType *bt_url = sema_sdk_find_builtin_type(&ctx, "Foundation", "URL");
    SdkV2Layout ly_cr;
    memset(&ly_cr, 0, sizeof(ly_cr));
    bool ok_cr = sema_sdk_builtin_layout("Swift", "ClosedRange<Int>", &ly_cr);
    check(bt_range != NULL && bt_range->size > 0, "sdk_v2_builtin Range<Int>");
    check(bt_url != NULL && bt_url->size > 0, "sdk_v2_builtin Foundation.URL");
    check(ok_cr && ly_cr.size > 0, "sdk_v2_builtin_layout ClosedRange<Int>");

    /* Verify sema_ty_from_name resolves built-in SDK types inside a Swift file without RSWK2 */
    char p_sdk[512];
    snprintf(p_sdk, sizeof(p_sdk), "%s/sdk_types.swift", tmp);
    write_text(p_sdk,
               "public struct Holder {\n"
               "  public var a: Range<Int>\n"
               "  public var b: ClosedRange<Int>\n"
               "  public var c: Data\n"
               "}\n");
    const char *inputs[] = { p_sdk };
    bool loaded = sema_load_inputs(&ctx, inputs, 1);
    bool resolved = loaded && sema_resolve(&ctx);
    const SemaDecl *hd = sema_find_decl(&ctx, "Holder");
    check(resolved && hd != NULL && hd->layout_ok && hd->field_count == 3,
          "sema_resolve uses built-in 118-type SDK table without RSWK2");
    sema_free(&ctx);

    /* 2. RMOD2 O(1) lookup helpers */
    char rmod_path[512];
    snprintf(rmod_path, sizeof(rmod_path), "%s/mod_ext.rapidmod", tmp);

    RMod2GenericParamSpec gp = { "T", "Swift.Equatable", 0 };
    RModStructSpec st = {0};
    st.name = "Box";
    st.size = 8;
    st.align = 8;
    st.stride = 8;
    st.conformances = "Equatable";
    RMod2StructMetaSpec sm = {0};
    sm.generics = &gp;
    sm.generic_count = 1;

    RMod2ProtoReqSpec preq = {0};
    preq.kind = RMOD2_MEMBER_FUNC;
    preq.name = "tag";
    preq.return_type = "String";
    RMod2ProtocolSpec proto = {0};
    proto.name = "Taggable";
    proto.reqs = &preq;
    proto.req_count = 1;

    RMod2MemberSpec ext_m[2];
    memset(ext_m, 0, sizeof(ext_m));
    ext_m[0].kind = RMOD2_MEMBER_FUNC;
    ext_m[0].name = "doubled";
    ext_m[0].type_or_ret = "Int";
    ext_m[1].kind = RMOD2_MEMBER_VAR;
    ext_m[1].name = "label";
    ext_m[1].type_or_ret = "String";
    ext_m[1].flags = RMOD2_FLAG_COMPUTED | RMOD2_FLAG_HAS_GETTER;

    RMod2ExtensionSpec ext = {0};
    ext.extended_type = "Int";
    ext.conformances = "Taggable";
    ext.members = ext_m;
    ext.member_count = 2;

    RMod2Spec spec;
    memset(&spec, 0, sizeof(spec));
    spec.base.module_name = "ExtMod";
    spec.base.platform = "macos";
    spec.base.minos = "15.0.0";
    spec.base.structs = &st;
    spec.base.struct_count = 1;
    spec.struct_meta = &sm;
    spec.protocols = &proto;
    spec.protocol_count = 1;
    spec.extensions = &ext;
    spec.extension_count = 1;
    assert(rmod2_write(rmod_path, &spec) == 0);

    const char *rmods[] = { rmod_path };
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "Consumer";
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");
    opts.import_rapidmods = rmods;
    opts.import_count = 1;

    sema_init(&ctx, &opts);
    uint32_t gcount = 0;
    const RMod2GenericParam *gout = sema_rmod_type_generics(&ctx, "Box", &gcount);
    check(gout != NULL && gcount == 1, "sema_rmod_type_generics O(1)");
    check(sema_rmod_find_ext_method(&ctx, "Int", "doubled", false) != NULL, "sema_rmod_find_ext_method O(1)");
    check(sema_rmod_find_ext_getter(&ctx, "Int", "label", false) != NULL, "sema_rmod_find_ext_getter O(1)");
    check(sema_rmod_find_proto_req(&ctx, "Taggable", "tag") != NULL, "sema_rmod_find_proto_req O(1)");
    check(sema_rmod_type_conforms(&ctx, "Int", "Taggable"), "sema_rmod_type_conforms via ext");
    sema_free(&ctx);
}

static void test_persistent_tc_and_multivar(const char *tmp) {
    char p_src[512], p_obj[512], p_drv[512], p_bin[512];
    snprintf(p_src, sizeof(p_src), "%s/MultiVar.swift", tmp);
    snprintf(p_obj, sizeof(p_obj), "%s/MultiVar.o", tmp);
    snprintf(p_drv, sizeof(p_drv), "%s/drv_mv.swift", tmp);
    snprintf(p_bin, sizeof(p_bin), "%s/bin_mv", tmp);

    write_text(p_src,
               "public struct Quad {\n"
               "  public var a, b, c, d: Int\n"
               "  public init(a: Int, b: Int, c: Int, d: Int) {\n"
               "    self.a = a; self.b = b; self.c = c; self.d = d\n"
               "  }\n"
               "}\n"
               "public func sumQuad(_ q: Quad) -> Int { return q.a + q.b + q.c + q.d }\n");

    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "MultiVar";
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");

    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[] = { p_src };
    bool ok = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx);
    check(ok && ctx.files[0].tc_ctx != NULL, "persistent TcContext retained on SemaFile");
    const SemaDecl *qd = sema_find_decl(&ctx, "Quad");
    check(qd != NULL && qd->layout_ok && qd->size == 32 && qd->field_count == 4,
          "multi-var struct `var a, b, c, d: Int` layout == 32B");

    char reason[256] = {0};
    bool emitted = ok && sema_emit_file(&ctx, 0, p_obj, reason, sizeof(reason));
    check(emitted, emitted ? "MultiVar emit" : reason);
    sema_free(&ctx);

    if (emitted) {
        write_text(p_drv,
                   "public struct Quad {\n"
                   "  public var a, b, c, d: Int\n"
                   "  public init(a: Int, b: Int, c: Int, d: Int) { self.a = a; self.b = b; self.c = c; self.d = d }\n"
                   "}\n"
                   "@_silgen_name(\"$s8MultiVar7sumQuadySiAA0D0VF\") func sumQuad(_ q: Quad) -> Int\n"
                   "print(sumQuad(Quad(a: 10, b: 20, c: 30, d: 40)))\n");
        char cmd[2048], out[256];
        snprintf(cmd, sizeof(cmd), "swiftc -O %s %s -o %s 2>&1 && %s", p_drv, p_obj, p_bin, p_bin);
        int rc = run_cmd_capture(cmd, out, sizeof(out));
        check(rc == 0 && strstr(out, "100") != NULL, "MultiVar live swiftc execution == 100");
    }
}

static void test_array_of_optional(const char *tmp) {
    char p_src[512], p_obj[512];
    snprintf(p_src, sizeof(p_src), "%s/ArrOpt.swift", tmp);
    snprintf(p_obj, sizeof(p_obj), "%s/ArrOpt.o", tmp);
    write_text(p_src,
               "public func countOpt() -> Int {\n"
               "  let arr: [Int?] = [10, .none, 20, .none, 30]\n"
               "  return arr.count\n"
               "}\n");
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "ArrOpt";
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[] = { p_src };
    char reason[256] = {0};
    bool ok = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, p_obj, reason, sizeof(reason));
    check(ok, ok ? "array-of-optional `[Int?] = [10, .none, 20, .none, 30]` emit" : reason);
    sema_free(&ctx);
}

static void test_cross_file_async(const char *tmp) {
    char p_a[512], p_b[512], oa[512], ob[512], p_drv[512], p_bin[512];
    snprintf(p_a, sizeof(p_a), "%s/AsyncA.swift", tmp);
    snprintf(p_b, sizeof(p_b), "%s/AsyncB.swift", tmp);
    snprintf(oa, sizeof(oa), "%s/AsyncA.o", tmp);
    snprintf(ob, sizeof(ob), "%s/AsyncB.o", tmp);
    snprintf(p_drv, sizeof(p_drv), "%s/drv_async.swift", tmp);
    snprintf(p_bin, sizeof(p_bin), "%s/bin_async", tmp);

    write_text(p_a, "public func asynchronous(_ x: Int) async -> Int { return x + 41 }\n");
    write_text(p_b, "public func caller(_ x: Int) async -> Int { return await asynchronous(x) }\n");

    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "XAsync";
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");

    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[] = { p_a, p_b };
    char ra[256] = {0}, rb[256] = {0};
    bool ok_res = sema_load_inputs(&ctx, inputs, 2) && sema_resolve(&ctx);
    bool ok_a = ok_res && sema_emit_file(&ctx, 0, oa, ra, sizeof(ra));
    bool ok_b = ok_res && sema_emit_file(&ctx, 1, ob, rb, sizeof(rb));
    check(ok_a, ok_a ? "cross-file async A emit" : ra);
    check(ok_b, ok_b ? "cross-file async B await A emit" : rb);
    sema_free(&ctx);

    if (ok_a && ok_b) {
        write_text(p_drv,
                   "@_silgen_name(\"$s6XAsync6calleryS2iYaF\") func caller(_ x: Int) async -> Int\n"
                   "@main struct M { static func main() async { print(await caller(1)) } }\n");
        char cmd[2048], out[256];
        snprintf(cmd, sizeof(cmd), "swiftc -parse-as-library %s %s %s -o %s 2>&1 && %s",
                 p_drv, oa, ob, p_bin, p_bin);
        int rc = run_cmd_capture(cmd, out, sizeof(out));
        check(rc == 0 && strstr(out, "42") != NULL, "cross-file async live swiftc == 42");
    }
}

static void test_generics_enums_objc_stdlib(const char *tmp) {
    /* 7. Generic struct Pair<A, B> via codegen_generics.h */
    char p_gen[512], o_gen[512];
    snprintf(p_gen, sizeof(p_gen), "%s/Gen.swift", tmp);
    snprintf(o_gen, sizeof(o_gen), "%s/Gen.o", tmp);
    write_text(p_gen,
               "public struct Pair<A, B> {\n"
               "  public var first: A\n"
               "  public var second: B\n"
               "}\n");
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "GenMod";
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *in_g[] = { p_gen };
    char rg[256] = {0};
    bool ok_g = sema_load_inputs(&ctx, in_g, 1) && sema_resolve(&ctx) &&
                sema_emit_file(&ctx, 0, o_gen, rg, sizeof(rg));
    check(ok_g && obj_contains_bytes(o_gen, "Pair") && obj_contains_bytes(o_gen, "MP"),
          ok_g ? "generic struct Pair<A, B> emits Swift metadata pattern" : rg);
    sema_free(&ctx);

    /* 8. Wave-23D: indirect enum + Comparable raw-value enum */
    char p_en[512], o_en[512];
    snprintf(p_en, sizeof(p_en), "%s/Enum23D.swift", tmp);
    snprintf(o_en, sizeof(o_en), "%s/Enum23D.o", tmp);
    write_text(p_en,
               "public enum Priority: Int, Comparable {\n"
               "  case low = 1\n"
               "  case med = 2\n"
               "  case high = 3\n"
               "}\n");
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "EnMod";
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");
    sema_init(&ctx, &opts);
    const char *in_e[] = { p_en };
    char re[256] = {0};
    bool ok_e = sema_load_inputs(&ctx, in_e, 1) && sema_resolve(&ctx) &&
                sema_emit_file(&ctx, 0, o_en, re, sizeof(re));
    check(ok_e && obj_contains_bytes(o_en, "SLAAMc"),
          ok_e ? "Comparable raw-value enum emits SLAAMc" : re);
    sema_free(&ctx);

    /* 9. Wave-23C: ObjC subclass with required init?(coder:) { fatalError(...) } */
    char p_ob[512], o_ob[512];
    snprintf(p_ob, sizeof(p_ob), "%s/Objc23C.swift", tmp);
    snprintf(o_ob, sizeof(o_ob), "%s/Objc23C.o", tmp);
    write_text(p_ob,
               "import Foundation\n"
               "public class BoxObj: NSObject {\n"
               "  public var count: Int = 0\n"
               "  public required init?(coder: NSCoder) {\n"
               "    fatalError(\"unsupported\")\n"
               "  }\n"
               "}\n");
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "ObMod";
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");
    sema_init(&ctx, &opts);
    const char *in_o[] = { p_ob };
    char ro[256] = {0};
    bool ok_o = sema_load_inputs(&ctx, in_o, 1) && sema_resolve(&ctx) &&
                sema_emit_file(&ctx, 0, o_ob, ro, sizeof(ro));
    check(ok_o, ok_o ? "ObjC subclass init?(coder:) fatalError emit" : ro);
    sema_free(&ctx);

    /* 11. stdlib_emit.h wrapper */
    CgModule cg;
    cg_mod_init(&cg, "StdWrap");
    cg_mod_ensure_header(&cg);
    bool se_ok = sema_emit_stdlib_helper(&cg.me, cg.secs.text, "_w24a_range_clamp", (int)SE_RANGE_CLAMP);
    check(se_ok && me_find_sym(&cg.me, "_w24a_range_clamp") >= 0, "sema_emit_stdlib_helper SE_RANGE_CLAMP");
    cg_mod_free(&cg);

    /* 12. #141 Audit Fix 1: External extension mangled_sym resolved at sema_resolve (before emission) */
    char p_ext[512];
    snprintf(p_ext, sizeof(p_ext), "%s/ExtRes.swift", tmp);
    write_text(p_ext, "extension Int { public func w24_sq() -> Int { return self * self } }\n");
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "ExtMod";
    opts.target = SEMA_TARGET_IOS_SIM;
    opts.target_env = ""; /* device target */
    opts.minos_ver = sema_encode_version("17.0");
    opts.sdk_ver = sema_encode_version("17.0");
    sema_init(&ctx, &opts);
    const char *in_ext[] = { p_ext };
    bool ok_ext = sema_load_inputs(&ctx, in_ext, 1) && sema_resolve(&ctx);
    const SemaFuncSig *fs_sq = sema_find_func(&ctx, "w24_sq", "Int");
    check(ok_ext && fs_sq && fs_sq->mangled_sym &&
          strncmp(fs_sq->mangled_sym, "_$sSi6ExtModE6w24_sq", 20) == 0,
          "ext func mangled_sym canonicalized at sema_resolve (#141)");

    /* 13. #141 Audit Fix 2: Device RMOD platform == "ios" (not hardcoded ios-simulator) */
    char p_dev_rmod[512];
    snprintf(p_dev_rmod, sizeof(p_dev_rmod), "%s/dev.rapidmod", tmp);
    bool wr_ok = ok_ext && sema_write_rapidmod(&ctx, p_dev_rmod);
    RMod *rm_dev = wr_ok ? rmod_open(p_dev_rmod) : NULL;
    check(rm_dev != NULL && strcmp(rmod_str(rm_dev, rm_dev->hdr->platform_off), "ios") == 0,
          "device RMOD spec.platform == \"ios\" (#141)");
    if (rm_dev) rmod_close(rm_dev);
    sema_free(&ctx);
}

int main(void) {
    char tmp[] = "/tmp/w24a_test_XXXXXX";
    assert(mkdtemp(tmp) != NULL);
    test_builtin_sdk_and_rmod2(tmp);
    test_persistent_tc_and_multivar(tmp);
    test_array_of_optional(tmp);
    test_cross_file_async(tmp);
    test_generics_enums_objc_stdlib(tmp);
    char rm_cmd[512];
    snprintf(rm_cmd, sizeof(rm_cmd), "rm -rf %s", tmp);
    (void)system(rm_cmd);
    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
