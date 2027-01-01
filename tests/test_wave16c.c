/*
 * test_wave16c.c -- Verification for Wave-16C:
 *   1. Exact byte-for-byte Swift 6.4.4 identifier word-substitution mangling (80 cases)
 *      plus live cross-check against swiftc when available.
 *   2. Slot-stability E2E tests for CG_EXPR_PRINT (arithmetic, struct fields,
 *      custom separator/terminator, ~Copyable without deinit).
 *   3. Direct codegen_fn verification of ~Copyable value-type deinit + print(t.id)
 *      (exact stdout "1\nbye\n").
 */
#include "../src/swift_mangle.h"
#include "../src/codegen_fn.h"
#include "../src/sema.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_pass = 0;
static int g_fail = 0;

static const char *find_rapid_ld(void) {
    const char *env_ld = getenv("RAPID_LD");
    static const char *cands[4];
    size_t n = 0;
    if (env_ld && env_ld[0]) cands[n++] = env_ld;
    cands[n++] = "linker/rapid-ld";
    cands[n++] = "../rapid-ld/rapid-ld";
    cands[n] = NULL;
    for (int i = 0; cands[i]; i++) {
        if (access(cands[i], X_OK) == 0) return cands[i];
    }
    return NULL;
}

static const char *find_symmap(void) {
    const char *env_map = getenv("RAPID_MACOS_SYMMAP");
    static const char *cands[3];
    size_t n = 0;
    if (env_map && env_map[0]) cands[n++] = env_map;
    cands[n++] = "linker/macos_symmap.bin";
    cands[n] = NULL;
    for (int i = 0; cands[i]; i++) {
        if (access(cands[i], R_OK) == 0) return cands[i];
    }
    return NULL;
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

static bool link_and_run(const char *name, const char *obj_path, const char *expected_out) {
    char exe_path[128], cmd[1024], link_out[2048], run_out[2048];
    snprintf(exe_path, sizeof(exe_path), "/tmp/w16c_%s", name);
    unlink(exe_path);

    const char *rld = find_rapid_ld();
    const char *symmap = find_symmap();
    int lrc = -1;
    if (rld && symmap) {
        snprintf(cmd, sizeof(cmd), "%s --platform macos --symmap %s -o %s %s 2>&1",
                 rld, symmap, exe_path, obj_path);
        lrc = run_cmd_capture(cmd, link_out, sizeof(link_out));
    }
    if (lrc != 0) {
        char sdk_path[256] = {0};
        run_cmd_capture("xcrun --sdk macosx --show-sdk-path", sdk_path, sizeof(sdk_path));
        size_t sl = strlen(sdk_path);
        while (sl > 0 && (sdk_path[sl - 1] == '\n' || sdk_path[sl - 1] == '\r')) sdk_path[--sl] = '\0';
        snprintf(cmd, sizeof(cmd),
                 "clang -arch arm64 -isysroot %s -L %s/usr/lib/swift -Wl,-rpath,/usr/lib/swift "
                 "-framework Foundation -framework CoreGraphics %s -lswiftCore -lswiftSwiftOnoneSupport "
                 "-lswift_Concurrency -o %s 2>&1",
                 sdk_path, sdk_path, obj_path, exe_path);
        lrc = run_cmd_capture(cmd, link_out, sizeof(link_out));
        if (lrc != 0) {
            printf("[FAIL] %s: link failed:\n%s\n", name, link_out);
            g_fail++;
            return false;
        }
    }

    snprintf(cmd, sizeof(cmd), "perl -e 'alarm 5; exec @ARGV' %s 2>&1", exe_path);
    int rrc = run_cmd_capture(cmd, run_out, sizeof(run_out));
    if (rrc != 0) {
        printf("[FAIL] %s: exit=%d out=%s\n", name, rrc, run_out);
        g_fail++;
        return false;
    }
    if (strcmp(run_out, expected_out) != 0) {
        printf("[FAIL] %s: stdout mismatch\n  expected: %s  got:      %s\n",
               name, expected_out, run_out);
        g_fail++;
        return false;
    }
    printf("[PASS] %s\n", name);
    g_pass++;
    return true;
}

static void check_e2e(const char *name, const char *swift_src, const char *expected_out) {
    char sw_path[128], obj_path[128], reason[256] = {0};
    snprintf(sw_path, sizeof(sw_path), "/tmp/w16c_%s.swift", name);
    snprintf(obj_path, sizeof(obj_path), "/tmp/w16c_%s.o", name);
    unlink(obj_path);
    write_text(sw_path, swift_src);

    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "W16CTest";
    opts.target = SEMA_TARGET_MACOS;
    opts.script_mode = true;

    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[1] = { sw_path };
    bool ok = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx);
    if (ok) ok = sema_emit_file(&ctx, 0, obj_path, reason, sizeof(reason));
    sema_free(&ctx);

    if (!ok) {
        printf("[FAIL] %s: compile failed: %s\n", name, reason);
        g_fail++;
        return;
    }
    link_and_run(name, obj_path, expected_out);
}

static void check_direct_noncopyable_deinit(void) {
    CgModule mod;
    cg_mod_init(&mod, "W16CNc");

    CgStructDesc st;
    memset(&st, 0, sizeof(st));
    st.name = "Token";
    st.nfields = 1;
    st.fields[0].name = "id";
    st.fields[0].type = cg_ty_int();
    st.fields[0].is_var = true;
    int sidx = cg_mod_add_struct(&mod, &st);
    assert(sidx == 0);
    assert(cg_fn_emit_struct_metadata(&mod, sidx));
    assert(cg_emit_struct_accessors(&mod, sidx));

    CgExpr bye_str;
    memset(&bye_str, 0, sizeof(bye_str));
    bye_str.kind = CG_EXPR_STRING_LIT;
    bye_str.type = cg_ty_string();
    bye_str.u.str_val.ptr = "bye";
    bye_str.u.str_val.len = 3;

    CgExpr print_bye;
    memset(&print_bye, 0, sizeof(print_bye));
    print_bye.kind = CG_EXPR_PRINT;
    print_bye.type = cg_ty_void();
    print_bye.u.print_call.nargs = 1;
    print_bye.u.print_call.args[0] = &bye_str;
    print_bye.u.print_call.arg_tys[0] = cg_ty_string();

    CgStmt deinit_stmt;
    memset(&deinit_stmt, 0, sizeof(deinit_stmt));
    deinit_stmt.kind = CG_STMT_EXPR;
    deinit_stmt.u.expr = &print_bye;

    const char *dsym = "_$s6W16CNc5TokenVfD";
    assert(cg_fn_emit_value_deinit(&mod, sidx, dsym, &deinit_stmt));

    CgExpr lit1;
    memset(&lit1, 0, sizeof(lit1));
    lit1.kind = CG_EXPR_INT_LIT;
    lit1.type = cg_ty_int();
    lit1.u.int_val = 1;

    CgExpr tok_init;
    memset(&tok_init, 0, sizeof(tok_init));
    tok_init.kind = CG_EXPR_STRUCT_INIT;
    tok_init.type = cg_ty_struct(&mod, sidx);
    tok_init.u.struct_init.struct_idx = sidx;
    tok_init.u.struct_init.nargs = 1;
    tok_init.u.struct_init.args[0] = &lit1;

    CgStmt var_t;
    memset(&var_t, 0, sizeof(var_t));
    var_t.kind = CG_STMT_VAR;
    var_t.u.var_decl.name = "t";
    var_t.u.var_decl.type = cg_ty_struct(&mod, sidx);
    var_t.u.var_decl.init = &tok_init;

    CgStmt deinit_reg;
    memset(&deinit_reg, 0, sizeof(deinit_reg));
    deinit_reg.kind = CG_STMT_DEINIT_SCOPE;
    deinit_reg.u.deinit_scope.var_name = "t";
    deinit_reg.u.deinit_scope.deinit_sym = dsym;

    CgExpr ref_t;
    memset(&ref_t, 0, sizeof(ref_t));
    ref_t.kind = CG_EXPR_VAR;
    ref_t.type = cg_ty_struct(&mod, sidx);
    ref_t.u.var_name = "t";

    CgExpr get_id;
    memset(&get_id, 0, sizeof(get_id));
    get_id.kind = CG_EXPR_FIELD;
    get_id.type = cg_ty_int();
    get_id.u.field.base = &ref_t;
    get_id.u.field.field_name = "id";

    CgExpr print_id;
    memset(&print_id, 0, sizeof(print_id));
    print_id.kind = CG_EXPR_PRINT;
    print_id.type = cg_ty_void();
    print_id.u.print_call.nargs = 1;
    print_id.u.print_call.args[0] = &get_id;
    print_id.u.print_call.arg_tys[0] = cg_ty_int();

    CgStmt stmt_print;
    memset(&stmt_print, 0, sizeof(stmt_print));
    stmt_print.kind = CG_STMT_EXPR;
    stmt_print.u.expr = &print_id;

    CgStmt *scope_stmts[3] = { &var_t, &deinit_reg, &stmt_print };
    CgStmt scope_body;
    memset(&scope_body, 0, sizeof(scope_body));
    scope_body.kind = CG_STMT_BLOCK;
    scope_body.u.block.stmts = scope_stmts;
    scope_body.u.block.count = 3;

    CgFuncDesc scope_fn;
    memset(&scope_fn, 0, sizeof(scope_fn));
    scope_fn.name = "scope";
    scope_fn.mangled_sym = "_$s6W16CNc5scopeyyF";
    scope_fn.ret_ty = cg_ty_void();
    scope_fn.owner_struct_idx = -1;
    scope_fn.is_public = true;
    scope_fn.body = &scope_body;
    assert(cg_emit_func(&mod, &scope_fn));

    CgExpr call_scope;
    memset(&call_scope, 0, sizeof(call_scope));
    call_scope.kind = CG_EXPR_CALL;
    call_scope.type = cg_ty_void();
    call_scope.u.call.sym = scope_fn.mangled_sym;
    call_scope.u.call.ret_ty = cg_ty_void();

    CgStmt main_stmt;
    memset(&main_stmt, 0, sizeof(main_stmt));
    main_stmt.kind = CG_STMT_EXPR;
    main_stmt.u.expr = &call_scope;

    assert(cg_fn_emit_script_main(&mod, &main_stmt));
    const char *obj_path = "/tmp/w16c_direct_deinit.o";
    assert(cg_mod_write_obj(&mod, obj_path, CG_PLAT_MACOS));
    cg_mod_free(&mod);

    link_and_run("direct_noncopyable_deinit", obj_path, "1\nbye\n");
}

typedef struct {
    const char *mod;
    const char *typ;
    const char *fn;
    const char *want;
} MangleCase;

static const MangleCase g_mangle_cases[] = {
    {"DemoModel", "DemoViewModel", "run", "_$s9DemoModel0a4ViewB0V3runyyF"},
    {"DemoModel", "DemoModelView", "run", "_$s9DemoModel0aB4ViewV3runyyF"},
    {"DemoModel", "DemoViewModel", "demoView", "_$s9DemoModel0a4ViewB0V04demoC0yyF"},
    {"FooBar", "FooBarBaz", "fooBar", "_$s6FooBar0aB3BazV03fooB0yyF"},
    {"FooBar", "FooBarBaz", "bazFooBar", "_$s6FooBar0aB3BazV03bazaB0yyF"},
    {"MyApp", "MyAppViewModel", "load", "_$s5MyApp0aB9ViewModelV4loadyyF"},
    {"MyApp", "MyAppView", "myApp", "_$s5MyApp0aB4ViewV02myB0yyF"},
    {"UserStore", "UserView", "userStore", "_$s9UserStore0A4ViewV04userB0yyF"},
    {"UserStore", "UserStoreView", "updateUser", "_$s9UserStore0aB4ViewV06updateA0yyF"},
    {"HTTPClient", "HTTPRequest", "sendHTTP", "_$s10HTTPClient11HTTPRequestV8sendHTTPyyF"},
    {"HTTPClient", "HTTPClientRequest", "httpClient", "_$s10HTTPClient0A7RequestV10httpClientyyF"},
    {"URLSession", "URLSessionTask", "runURL", "_$s10URLSession0A4TaskV6runURLyyF"},
    {"URLBox", "BoxURL", "getBox", "_$s6URLBox6BoxURLV03getB0yyF"},
    {"Foo", "FooFoo", "fooFooFoo", "_$s3Foo0aA0V03fooaA0yyF"},
    {"Foo", "FooBar", "barFoo", "_$s3Foo0A3BarV03barA0yyF"},
    {"FooBar", "BarFoo", "fooBarBar", "_$s6FooBar0bA0V03foobB0yyF"},
    {"AlphaBeta", "AlphaGamma", "betaGamma", "_$s9AlphaBeta0A5GammaV04betaC0yyF"},
    {"OneTwo", "TwoThree", "threeOne", "_$s6OneTwo0B5ThreeV05threeA0yyF"},
    {"OneTwo", "OneTwoThreeFour", "fourThreeTwoOne", "_$s6OneTwo0aB9ThreeFourV04fourcbA0yyF"},
    {"ViewModel", "HomeViewModel", "homeView", "_$s9ViewModel04HomeaB0V04homeA0yyF"},
    {"ViewModel", "ViewModelBuilder", "buildViewModel", "_$s9ViewModel0aB7BuilderV05buildaB0yyF"},
    {"AppState", "AppStateStore", "resetAppState", "_$s8AppState0aB5StoreV05resetaB0yyF"},
    {"DataStore", "DataStoreManager", "manageData", "_$s9DataStore0aB7ManagerV06manageA0yyF"},
    {"Net", "NetService", "netService", "_$s3Net0A7ServiceV03netB0yyF"},
    {"NetService", "ServiceNet", "net", "_$s10NetService0bA0V3netyyF"},
    {"JSONAPI", "JSONParser", "parseJSON", "_$s7JSONAPI10JSONParserV9parseJSONyyF"},
    {"XMLDOM", "XMLNode", "xmlToHTML", "_$s6XMLDOM7XMLNodeV9xmlToHTMLyyF"},
    {"HTMLParser", "HTMLDOMNode", "getHTML", "_$s10HTMLParser11HTMLDOMNodeV7getHTMLyyF"},
    {"iOSApp", "iOSView", "runiOS", "_$s6iOSApp7iOSViewV6runiOSyyF"},
    {"xURL", "yURL", "zURL", "_$s4xURL01yA0V01zA0yyF"},
    {"AB", "ABCD", "abCD", "_$s2AB4ABCDV4abCDyyF"},
    {"ABC", "ABCDef", "defABC", "_$s3ABC6ABCDefV03defA0yyF"},
    {"UIKitExt", "UIViewHelper", "layoutUIView", "_$s8UIKitExt12UIViewHelperV06layoutC0yyF"},
    {"PDFKit", "PDFDocument", "openPDF", "_$s6PDFKit11PDFDocumentV7openPDFyyF"},
    {"CGFloatUtil", "CGPointExt", "toCGPoint", "_$s11CGFloatUtil10CGPointExtV02toC0yyF"},
    {"NSObject", "NSObjectRef", "nsObject", "_$s8NSObject0A3RefV8nsObjectyyF"},
    {"UIView", "UIViewController", "uiView", "_$s6UIView0A10ControllerV6uiViewyyF"},
    {"HTTPSServer", "HTTPSClient", "serverHTTPS", "_$s11HTTPSServer11HTTPSClientV11serverHTTPSyyF"},
    {"AVPlayerItem", "AVPlayerLayer", "playerAV", "_$s12AVPlayerItem0A5LayerV8playerAVyyF"},
    {"SQLiteDB", "SQLiteRow", "dbSQLite", "_$s8SQLiteDB0A3RowV02dbA0yyF"},
    {"A1", "A1B2", "a1b2", "_$s2A10A2B2V4a1b2yyF"},
    {"V2API", "V2Client", "callV2", "_$s5V2API0A6ClientV04callA0yyF"},
    {"B04", "B04Item", "getB04", "_$s3B040A4ItemV03getA0yyF"},
    {"T7", "T7Service", "t7Run", "_$s2T70A7ServiceV5t7RunyyF"},
    {"My2ndApp", "My2ndView", "my2ndFunc", "_$s8My2ndApp0A4ViewV9my2ndFuncyyF"},
    {"Item1", "Item12", "getItem1", "_$s5Item16Item12V03getA0yyF"},
    {"App3D", "View3D", "render3D", "_$s5App3D6View3DV8render3DyyF"},
    {"H2O", "H2OMolecule", "makeH2O", "_$s3H2O0A9OMoleculeV04makeA1OyyF"},
    {"S123", "S123T456", "run123", "_$s4S1230A4T456V6run123yyF"},
    {"V100Beta", "V100Alpha", "v100Beta", "_$s8V100Beta0A5AlphaV04v100B0yyF"},
    {"A0B0", "B0A0", "a0B0", "_$s4A0B00bA0V02a0B0yyF"},
    {"MyHTTP2Client", "HTTP2Request", "sendHTTP2", "_$s13MyHTTP2Client0B7RequestV04sendB0yyF"},
    {"iPhone16Pro", "iPhone16Max", "check16Pro", "_$s11iPhone16Pro01iA3MaxV07check16B0yyF"},
    {"Mod_A", "Type_A", "fn_a", "_$s5Mod_A6Type_AV4fn_ayyF"},
    {"My_Mod", "My_Type", "my_func", "_$s6My_Mod0A5_TypeV7my_funcyyF"},
    {"_Private", "_Helper", "_work", "_$s8_Private7_HelperV5_workyyF"},
    {"a_b", "a_b_c", "a_b_c_d", "_$s3a_b5a_b_cV7a_b_c_dyyF"},
    {"Foo_Bar", "Foo_Baz", "bar_baz", "_$s7Foo_Bar0A4_BazV7bar_bazyyF"},
    {"Foo123Bar", "Bar123Foo", "foo123Bar", "_$s9Foo123Bar9Bar123FooV06foo123B0yyF"},
    {"Foo__Bar", "Bar__Foo", "foo__Bar", "_$s8Foo__Bar0b2__A0V05foo__B0yyF"},
    {"Swift_UI_View", "UI_View_Swift", "swiftUIView", "_$s13Swift_UI_View0b1_c1_A0V11swiftUIViewyyF"},
    {"FOO_BAR", "BAR_FOO", "FOO_BAR_FOO", "_$s7FOO_BAR0b1_A0V0a1_b1_A0yyF"},
    {"fooBar_fooBar", "fooBarBaz_fooBar", "baz_fooBar", "_$s07fooBar_aB00ab4Baz_aB0V04baz_aB0yyF"},
    {"Test1_2_3", "Test1_2_4", "Test1_Test2", "_$s9Test1_2_30A4_2_4V0A6_Test2yyF"},
    {"MyApp_", "MyApp_View", "MyApp_View_", "_$s6MyApp_0aB5_ViewV0ab1_C1_yyF"},
    {"_MyApp", "_MyAppView", "_MyApp_", "_$s6_MyApp01_aB4ViewV01_aB1_yyF"},
    {"URL_Session_URL", "Session_URL_Task", "run_URL_Session", "_$s012URL_Session_A00b1_A5_TaskV04run_a1_B0yyF"},
    {"FooBarBaz", "FooBarBazQux", "fooBarBazQux", "_$s9FooBarBaz0abC3QuxV03foobcD0yyF"},
    {"RedGreenBlue", "GreenBlueRed", "blueRedGreen", "_$s12RedGreenBlue0bcA0V04blueaB0yyF"},
    {"Main", "NodeNodeNode", "nodeNode", "_$s4Main04NodebB0V04nodeB0yyF"},
    {"Main", "GetGetSetSet", "getSetGet", "_$s4Main03Getb3SetC0V03getcB0yyF"},
    {"AaaBbb", "AaaBbbAaa", "bbbAaaBbb", "_$s6AaaBbb0abA0V03bbbaB0yyF"},
    {"WordOne", "WordOneWordTwo", "wordTwoWordOne", "_$s7WordOne0abA3TwoV04wordcaB0yyF"},
    {"SwiftMod", "SwiftType", "swiftSwift", "_$s8SwiftMod0A4TypeV05swiftA0yyF"},
    {"FooBar", "FooBarXFoo", "fooBarXFoo", "_$s6FooBar0aB4XFooV03foobC0yyF"},
    {"Mod", "FooBarFoo", "barFooBar", "_$s3Mod06FooBarB0V03barbC0yyF"},
    {"Mod", "AbAbAbAb", "abAbAb", "_$s3Mod02AbbbB0V02abbB0yyF"},
    {"Mod", "AaaXxxAaaYyyAaa", "AaaZzzAaa", "_$s3Mod06AaaXxxb3YyyB0V0b3ZzzB0yyF"},
    {"AlphaBetaGammaDelta", "xAlphaYBetaZGammaWDeltaQ", "DeltaBetaAlphaGamma", "_$s19AlphaBetaGammaDelta01xA18YBetaZGammaWDeltaQV0dbaC0yyF"},
    {"AaBbCcDdEeFfGgHhIiJjKkLlMm", "NnOoPpQqRrSsTtUuVvWwXxYyZz", "AaMmNnZz", "_$s26AaBbCcDdEeFfGgHhIiJjKkLlMm26NnOoPpQqRrSsTtUuVvWwXxYyZzV0amnZ0yyF"},
};

static void check_mangling_parity(void) {
    int n = (int)(sizeof(g_mangle_cases) / sizeof(g_mangle_cases[0]));
    int ok = 0;
    for (int i = 0; i < n; i++) {
        const MangleCase *c = &g_mangle_cases[i];
        SmWordTable wt;
        sm_init(&wt);
        char buf[512] = "_$s";
        size_t pos = 3;
        bool b1 = sm_append_ident(buf, sizeof(buf), &pos, &wt, c->mod);
        bool b2 = sm_append_ident(buf, sizeof(buf), &pos, &wt, c->typ);
        assert(b1 && b2 && pos + 8 < sizeof(buf));
        buf[pos++] = 'V';
        buf[pos] = '\0';
        bool b3 = sm_append_ident(buf, sizeof(buf), &pos, &wt, c->fn);
        assert(b3 && pos + 4 < sizeof(buf));
        memcpy(buf + pos, "yyF", 4);
        if (strcmp(buf, c->want) == 0) {
            ok++;
        } else {
            printf("[FAIL] mangle %s.%s.%s\n  got:  %s\n  want: %s\n",
                   c->mod, c->typ, c->fn, buf, c->want);
            g_fail++;
        }
    }
    if (ok == n) {
        printf("[PASS] swift_mangle_parity (%d/%d exact Swift 6.4.4 match)\n", ok, n);
        g_pass++;
    }

    char dummy[4] = {0};
    if (run_cmd_capture("command -v swiftc >/dev/null 2>&1", dummy, sizeof(dummy)) == 0) {
        static const int live_idxs[] = { 0, 1, 3, 5, 8, 9, 13, 18, 40, 51, 61, 67, 70, 79 };
        int nl = (int)(sizeof(live_idxs) / sizeof(live_idxs[0]));
        int live_ok = 0;
        for (int k = 0; k < nl; k++) {
            const MangleCase *c = &g_mangle_cases[live_idxs[k]];
            char sw[128], obj[128], src[256], cmd[512], out[4096];
            snprintf(sw, sizeof(sw), "/tmp/w16c_live_%d.swift", k);
            snprintf(obj, sizeof(obj), "/tmp/w16c_live_%d.o", k);
            snprintf(src, sizeof(src),
                     "public struct %s { public init() {}; public func %s() {} }\n",
                     c->typ, c->fn);
            write_text(sw, src);
            snprintf(cmd, sizeof(cmd),
                     "perl -e 'alarm 5; exec @ARGV' swiftc -emit-object -module-name %s "
                     "-parse-as-library %s -o %s 2>&1 && nm -gU %s",
                     c->mod, sw, obj, obj);
            int rc = run_cmd_capture(cmd, out, sizeof(out));
            if (rc == 0 && strstr(out, c->want) != NULL) {
                live_ok++;
            } else {
                printf("[FAIL] live swiftc %s.%s.%s missing %s\n",
                       c->mod, c->typ, c->fn, c->want);
                g_fail++;
            }
            unlink(sw);
            unlink(obj);
        }
        if (live_ok == nl) {
            printf("[PASS] live_swiftc_mangle_check (%d/%d)\n", live_ok, nl);
            g_pass++;
        }
    }
}

int main(void) {
    check_mangling_parity();

    check_e2e("print_expr_slots",
        "let a = 10\n"
        "let b = 32\n"
        "print(a + b)\n"
        "print(a * b, b - a)\n"
        "print(a + b, separator: \"-\", terminator: \"!\\n\")\n"
        "var total = 0\n"
        "for i in 1...4 {\n"
        "    total += i\n"
        "}\n"
        "print(total)\n",
        "42\n320 22\n42!\n10\n");

    check_e2e("print_struct_field_slots",
        "struct Pair {\n"
        "    var x: Int\n"
        "    var y: Int\n"
        "}\n"
        "func show(_ p: Pair) {\n"
        "    print(p.x)\n"
        "    print(p.y)\n"
        "    print(p.x + p.y)\n"
        "    print(p.x, p.y)\n"
        "}\n"
        "let p = Pair(x: 7, y: 15)\n"
        "show(p)\n",
        "7\n15\n22\n7 15\n");

    check_e2e("noncopyable_no_deinit",
        "struct Token: ~Copyable {\n"
        "    var id: Int\n"
        "}\n"
        "func scope() {\n"
        "    let t = Token(id: 1)\n"
        "    print(t.id)\n"
        "}\n"
        "scope()\n",
        "1\n");

    check_direct_noncopyable_deinit();

    printf("\n=== test_wave16c: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
