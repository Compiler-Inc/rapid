#define _POSIX_C_SOURCE 200809L

#include "../sdk/sdk_swift_v2.h"
#include "../src/arena.h"
#include "../src/ast.h"
#include "../src/parser.h"
#include "../src/typecheck.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, fmt, ...)                                                      \
    do {                                                                           \
        if (cond) {                                                                \
            g_pass++;                                                              \
        } else {                                                                   \
            g_fail++;                                                              \
            fprintf(stderr, "FAIL [%s:%d]: " fmt "\n", __FILE__, __LINE__,         \
                    ##__VA_ARGS__);                                                \
        }                                                                          \
    } while (0)

static uint64_t fnv1a_str(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    while (*s) {
        h ^= (uint64_t)(unsigned char)(*s++);
        h *= 1099511628211ULL;
    }
    return h;
}

static bool has_diag_substr(const TcContext *ctx, const char *needle) {
    uint32_t n = tc_diag_count(ctx);
    for (uint32_t i = 0; i < n; i++) {
        const TcDiag *d = tc_diag_at(ctx, i);
        if (d && d->msg && strstr(d->msg, needle) != NULL) return true;
    }
    return false;
}

static bool check_swift_src(const SdkSwiftV2 *sdk_v2, const char *src,
                            const char *expect_err_substr, const char *label) {
    Arena arena;
    arena_init(&arena, 65536);
    ParseResult pres;
    memset(&pres, 0, sizeof(pres));
    SourceFile *sf = parse_source_file(&arena, src, (uint32_t)strlen(src), &pres);
    if (!sf || !pres.ok) {
        fprintf(stderr, "FAIL [%s]: parse failed (errors=%u, msg=%s)\n",
                label, pres.error_count, pres.first_error.msg ? pres.first_error.msg : "");
        arena_free(&arena);
        g_fail++;
        return false;
    }

    TcOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.sdk_v2 = sdk_v2;
    opts.check_missing_return = true;
    opts.max_errors = 64;

    TcContext *tc = tc_create(&opts);
    TcResult res;
    memset(&res, 0, sizeof(res));
    bool ok = tc_check_file(tc, sf, &res);

    bool matched = false;
    if (!expect_err_substr) {
        if (ok && res.error_count == 0) {
            matched = true;
        } else {
            fprintf(stderr, "FAIL [%s]: expected 0 errors, got %u:\n", label, res.error_count);
            tc_print_diags(tc, stderr);
        }
    } else {
        if (!ok && res.error_count > 0 && has_diag_substr(tc, expect_err_substr)) {
            matched = true;
        } else {
            fprintf(stderr, "FAIL [%s]: expected error containing '%s', got %u errors:\n",
                    label, expect_err_substr, res.error_count);
            tc_print_diags(tc, stderr);
        }
    }

    if (matched) g_pass++;
    else g_fail++;

    tc_destroy(tc);
    arena_free(&arena);
    return matched;
}

/* =========================================================================
 * Synthetic RSWK2 ObjC table for cycle guard & depth cap testing
 * ========================================================================= */
static void test_objc_cycle_and_depth_guard(void) {
    enum { N_CHAIN = 36, N_CLS = 3 + N_CHAIN };
    SdkV2Header hdr;
    SdkV2ObjcClass classes[N_CLS];
    SdkV2HtSlot1 ht[128];
    char strtab[2048];
    uint32_t str_pos = 1; /* offset 0 is "" */
    memset(&hdr, 0, sizeof(hdr));
    memset(classes, 0, sizeof(classes));
    memset(strtab, 0, sizeof(strtab));
    for (uint32_t i = 0; i < 128; i++) {
        ht[i].index = SDK_V2_EMPTY_SLOT;
        ht[i].hash_hi = 0;
    }

    const char *names[N_CLS];
    char chain_names[N_CHAIN][16];
    names[0] = "CycA";
    names[1] = "CycB";
    names[2] = "SelfCyc";
    for (int i = 0; i < N_CHAIN; i++) {
        snprintf(chain_names[i], sizeof(chain_names[i]), "Deep%d", i);
        names[3 + i] = chain_names[i];
    }

    uint32_t name_offs[N_CLS];
    for (uint32_t i = 0; i < N_CLS; i++) {
        size_t len = strlen(names[i]);
        name_offs[i] = str_pos;
        memcpy(strtab + str_pos, names[i], len + 1u);
        str_pos += (uint32_t)(len + 1u);

        uint64_t h = fnv1a_str(names[i]);
        uint32_t slot = (uint32_t)h & 127u;
        while (ht[slot].index != SDK_V2_EMPTY_SLOT) slot = (slot + 1u) & 127u;
        ht[slot].index = i;
        ht[slot].hash_hi = (uint32_t)(h >> 32);
    }

    /* CycA -> CycB -> CycA */
    classes[0].name_off = name_offs[0];
    classes[0].super_name_off = name_offs[1];
    classes[0].super_idx = 1u;

    classes[1].name_off = name_offs[1];
    classes[1].super_name_off = name_offs[0];
    classes[1].super_idx = 0u;

    /* SelfCyc -> SelfCyc */
    classes[2].name_off = name_offs[2];
    classes[2].super_name_off = name_offs[2];
    classes[2].super_idx = 2u;

    /* Deep0 -> Deep1 -> ... -> Deep35 */
    for (int i = 0; i < N_CHAIN; i++) {
        uint32_t idx = 3u + (uint32_t)i;
        classes[idx].name_off = name_offs[idx];
        if (i + 1 < N_CHAIN) {
            classes[idx].super_name_off = name_offs[idx + 1u];
            classes[idx].super_idx = idx + 1u;
        } else {
            classes[idx].super_name_off = 0u;
            classes[idx].super_idx = SDK_V2_EMPTY_SLOT;
        }
    }

    hdr.nobjc_classes = N_CLS;
    hdr.objc_class_ht_cap = 128u;
    hdr.strtab_size = str_pos;

    SdkSwiftV2 syn;
    memset(&syn, 0, sizeof(syn));
    syn.fd = -1;
    syn.hdr = &hdr;
    syn.objc_classes = classes;
    syn.objc_class_ht = ht;
    syn.strtab = strtab;
    syn.strtab_size = str_pos;

    /* Cycle checks must terminate cleanly and return false for unreachable supers */
    CHECK(!sdk_v2_is_objc_subclass(&syn, "CycA", "NSObject"), "cycle CycA->NSObject should be false");
    CHECK(!sdk_v2_is_objc_subclass(&syn, "SelfCyc", "NSObject"), "self-cycle SelfCyc->NSObject should be false");
    CHECK(sdk_v2_is_objc_subclass(&syn, "CycA", "CycB"), "CycA->CycB should be true");
    CHECK(sdk_v2_is_objc_subclass(&syn, "CycA", "CycA"), "CycA->CycA should be true");

    /* Depth cap is 32 hops */
    CHECK(sdk_v2_is_objc_subclass(&syn, "Deep0", "Deep31"), "Deep0->Deep31 within depth 32");
    CHECK(!sdk_v2_is_objc_subclass(&syn, "Deep0", "Deep35"), "Deep0->Deep35 exceeds depth cap 32");
}

/* =========================================================================
 * Real RSWK2 ObjC hierarchy & 8-byte ARC layout tests
 * ========================================================================= */
static void test_sdk_v2_objc_apis(const SdkSwiftV2 *sdk) {
    /* Positive subclass chains */
    CHECK(sdk_v2_is_objc_subclass(sdk, "UIStackView", "UIStackView"), "UIStackView == UIStackView");
    CHECK(sdk_v2_is_objc_subclass(sdk, "UIStackView", "UIView"), "UIStackView -> UIView");
    CHECK(sdk_v2_is_objc_subclass(sdk, "UIStackView", "UIResponder"), "UIStackView -> UIResponder");
    CHECK(sdk_v2_is_objc_subclass(sdk, "UIStackView", "NSObject"), "UIStackView -> NSObject");
    CHECK(sdk_v2_is_objc_subclass(sdk, "UIStackView", "AnyObject"), "UIStackView -> AnyObject");
    CHECK(sdk_v2_is_objc_subclass(sdk, "UILabel", "UIView"), "UILabel -> UIView");
    CHECK(sdk_v2_is_objc_subclass(sdk, "UIViewController", "UIResponder"), "UIViewController -> UIResponder");
    CHECK(sdk_v2_is_objc_subclass(sdk, "NSMutableAttributedString", "NSAttributedString"),
          "NSMutableAttributedString -> NSAttributedString");
    CHECK(sdk_v2_is_objc_subclass(sdk, "NSMutableAttributedString", "NSObject"),
          "NSMutableAttributedString -> NSObject");
    CHECK(sdk_v2_is_objc_subclass(sdk, "CAAnimation", "NSObject"), "CAAnimation -> NSObject");
    CHECK(sdk_v2_is_objc_subclass(sdk, "UIColor", "NSObject"), "UIColor -> NSObject");
    CHECK(sdk_v2_is_objc_subclass(sdk, "UIFont", "NSObject"), "UIFont -> NSObject");
    CHECK(sdk_v2_is_objc_subclass(sdk, "UIImage", "NSObject"), "UIImage -> NSObject");
    CHECK(sdk_v2_is_objc_subclass(sdk, "NSObject", "NSObject"), "NSObject == NSObject");
    CHECK(sdk_v2_is_objc_subclass(sdk, "NSObject", "AnyObject"), "NSObject -> AnyObject");
    CHECK(sdk_v2_is_objc_subclass(sdk, "NSArray", "NSObject"), "NSArray -> NSObject");
    CHECK(sdk_v2_is_objc_subclass(sdk, "AVSpeechSynthesisProviderAudioUnit", "AUAudioUnit"),
          "AVSpeechSynthesisProviderAudioUnit -> AUAudioUnit (super_name fallback)");

    /* Negative subclass checks */
    CHECK(!sdk_v2_is_objc_subclass(sdk, "UIView", "UIStackView"), "UIView -> UIStackView must be false");
    CHECK(!sdk_v2_is_objc_subclass(sdk, "NSString", "UIView"), "NSString -> UIView must be false");
    CHECK(!sdk_v2_is_objc_subclass(sdk, "NSAttributedString", "NSMutableAttributedString"),
          "NSAttributedString -> NSMutableAttributedString must be false");
    CHECK(!sdk_v2_is_objc_subclass(sdk, "UITableViewDelegate", "NSObject"),
          "protocol UITableViewDelegate -> NSObject must be false");
    CHECK(!sdk_v2_is_objc_subclass(sdk, "UITableViewDelegate", "AnyObject"),
          "protocol UITableViewDelegate -> AnyObject must be false");
    CHECK(!sdk_v2_is_objc_subclass(sdk, "NSProxy", "NSObject"),
          "NSProxy -> NSObject must be false");
    CHECK(!sdk_v2_is_objc_subclass(sdk, "NoSuchClassXYZ", "UIView"), "unknown sub must be false");
    CHECK(!sdk_v2_is_objc_subclass(sdk, "UIView", "NoSuchClassXYZ"), "unknown super must be false");
    CHECK(!sdk_v2_is_objc_subclass(sdk, "NoSuchClassXYZ", "NoSuchClassXYZ"), "unknown eq must be false");
    CHECK(!sdk_v2_is_objc_subclass(NULL, "UIView", "UIView"), "NULL sdk must be false");
    CHECK(!sdk_v2_is_objc_subclass(sdk, NULL, "UIView"), "NULL sub must be false");
    CHECK(!sdk_v2_is_objc_subclass(sdk, "UIView", NULL), "NULL super must be false");

    /* 8-byte ARC class layout for ALL ObjC classes in RSWK2 */
    uint32_t total = sdk->hdr->nobjc_classes;
    uint32_t misses = 0;
    uint32_t bad_metrics = 0;
    CHECK(total >= 2386u, "expected >= 2386 ObjC entries, got %u", total);
    for (uint32_t i = 0; i < total; i++) {
        const char *name = sdk_v2_str(sdk, sdk->objc_classes[i].name_off);
        SdkV2Layout ly;
        memset(&ly, 0xAA, sizeof(ly));
        if (!sdk_v2_lookup_objc_layout(sdk, name, &ly)) {
            misses++;
            if (misses <= 5) fprintf(stderr, "  MISS objc layout: %s\n", name);
            continue;
        }
        if (ly.size != 8u || ly.align != 8u || ly.stride != 8u || ly.is_pod != 0u ||
            (ly.flags & SDK_V2_LAYOUT_FLAG_REFERENCE) == 0u) {
            bad_metrics++;
            if (bad_metrics <= 5) {
                fprintf(stderr, "  BAD objc layout: %s (sz=%u al=%u st=%u pod=%u fl=%u)\n",
                        name, ly.size, ly.align, ly.stride, ly.is_pod, ly.flags);
            }
        }
    }
    CHECK(misses == 0u, "objc layout misses=%u (total=%u)", misses, total);
    CHECK(bad_metrics == 0u, "objc layout bad_metrics=%u (total=%u)", bad_metrics, total);
    printf("  ObjC layout sweep: %u/%u OK (0 misses, all 8B/8B non-trivial ref)\n",
           total - misses - bad_metrics, total);

    /* sdk_v2_find_layout fallback checks */
    SdkV2Layout ly;
    const struct { const char *mod; const char *name; } find_checks[] = {
        { "UIKit", "UIView" },
        { "UIKit", "UIStackView" },
        { "UIKit", "UILabel" },
        { "UIKit", "UIImage" },
        { "UIKit", "UIColor" },
        { "UIKit", "UIFont" },
        { "UIKit", "UIViewController" },
        { "Foundation", "NSAttributedString" },
        { "Foundation", "NSMutableAttributedString" },
        { "QuartzCore", "CAAnimation" },
        { "ObjectiveC", "NSObject" },
    };
    for (size_t i = 0; i < sizeof(find_checks) / sizeof(find_checks[0]); i++) {
        bool ok = sdk_v2_find_layout(sdk, find_checks[i].mod, find_checks[i].name, &ly);
        CHECK(ok, "sdk_v2_find_layout(%s, %s) failed", find_checks[i].mod, find_checks[i].name);
        if (ok) {
            CHECK(ly.size == 8u && ly.align == 8u && ly.stride == 8u && ly.is_pod == 0u &&
                  (ly.flags & SDK_V2_LAYOUT_FLAG_REFERENCE) != 0u,
                  "unexpected layout for %s.%s", find_checks[i].mod, find_checks[i].name);
        }
    }

    /* sdk_v2_type_layout fallback for ObjC-backed Swift types */
    const SdkV2Type *stack_ty = sdk_v2_find_type(sdk, "UIKit", "UIStackView");
    CHECK(stack_ty != NULL, "missing UIKit.UIStackView type");
    if (stack_ty) {
        uint32_t tidx = (uint32_t)(stack_ty - sdk->types);
        CHECK(sdk_v2_type_layout(sdk, tidx, &ly) && ly.size == 8u && ly.align == 8u,
              "sdk_v2_type_layout failed for UIStackView");
    }

    /* Negative layout checks */
    CHECK(!sdk_v2_lookup_objc_layout(sdk, "NoSuchObjcClass_W15B", &ly), "negative objc layout hit");
    CHECK(!sdk_v2_lookup_objc_layout(NULL, "UIView", &ly), "NULL sdk objc layout hit");
    CHECK(!sdk_v2_lookup_objc_layout(sdk, NULL, &ly), "NULL name objc layout hit");
    CHECK(!sdk_v2_find_layout(sdk, "NoSuchMod_W15B", "UIView", &ly), "bad mod find_layout hit");
    CHECK(!sdk_v2_find_layout(sdk, "UIKit", "NoSuchType_W15B", &ly), "bad type find_layout hit");
    CHECK(!sdk_v2_find_layout(sdk, "UIKit", "UITableViewDelegate", &ly),
          "protocol should not get class layout in find_layout");
}

/* =========================================================================
 * Typechecker tests: upcasting, computed properties, mutability / let
 * ========================================================================= */
static void test_typechecker_wave15b(const SdkSwiftV2 *sdk) {
    /* --- Upcasting (positive) --- */
    check_swift_src(sdk,
        "import UIKit\n"
        "func makeView() -> UIView {\n"
        "    let s = UIStackView()\n"
        "    return s\n"
        "}\n",
        NULL, "upcast_return_stackview_to_view");

    check_swift_src(sdk,
        "import UIKit\n"
        "func makeLabelView() -> UIView {\n"
        "    return UILabel()\n"
        "}\n",
        NULL, "upcast_return_label_to_view");

    check_swift_src(sdk,
        "import Foundation\n"
        "func makeAttr() -> NSAttributedString {\n"
        "    let m = NSMutableAttributedString()\n"
        "    return m\n"
        "}\n",
        NULL, "upcast_return_mutable_attr_str");

    check_swift_src(sdk,
        "import UIKit\n"
        "func accept(_ v: UIView) {}\n"
        "func run() {\n"
        "    let s = UIStackView()\n"
        "    let v: UIView = s\n"
        "    accept(s)\n"
        "    accept(v)\n"
        "}\n",
        NULL, "upcast_assign_and_pass_uiview");

    check_swift_src(sdk,
        "import UIKit\n"
        "func asObj() -> AnyObject { return UIStackView() }\n"
        "func asNSObj() -> NSObject { return UIStackView() }\n"
        "func asResp() -> UIResponder { return UIStackView() }\n",
        NULL, "upcast_objc_to_anyobject_nsobject_responder");

    check_swift_src(sdk,
        "import UIKit\n"
        "class MyStack: UIStackView {}\n"
        "func make() -> UIView { return MyStack() }\n"
        "func makeObj() -> AnyObject { return MyStack() }\n",
        NULL, "upcast_local_subclass_of_objc");

    check_swift_src(sdk,
        "class Base {}\n"
        "class Sub: Base {}\n"
        "func makeBase() -> Base { return Sub() }\n"
        "func makeAnyObj() -> AnyObject { return Sub() }\n"
        "func accept(_ b: Base) {}\n"
        "func run() { accept(Sub()) }\n",
        NULL, "upcast_local_swift_class");

    /* --- Downcasting without as?/as! (negative) --- */
    check_swift_src(sdk,
        "import UIKit\n"
        "func bad(_ v: UIView) -> UIStackView {\n"
        "    return v\n"
        "}\n",
        "cannot convert return expression", "reject_downcast_uiview_to_uistackview");

    check_swift_src(sdk,
        "import Foundation\n"
        "func bad(_ s: NSAttributedString) -> NSMutableAttributedString {\n"
        "    return s\n"
        "}\n",
        "cannot convert return expression", "reject_downcast_attr_str");

    check_swift_src(sdk,
        "class Base {}\n"
        "class Sub: Base {}\n"
        "func bad(_ b: Base) -> Sub {\n"
        "    return b\n"
        "}\n",
        "cannot convert return expression", "reject_downcast_local_class");

    check_swift_src(sdk,
        "import Foundation\n"
        "import UIKit\n"
        "func bad(_ s: NSString) -> UIView {\n"
        "    return s\n"
        "}\n",
        "cannot convert return expression", "reject_unrelated_nsstring_to_uiview");

    /* --- Computed property implicit single-expression returns --- */
    check_swift_src(sdk,
        "struct Box {\n"
        "    var x: Int = 3\n"
        "    var doubled: Int { x * 2 }\n"
        "    var explicitGet: Int { get { x + 1 } }\n"
        "    var withReturn: Int { let t = x + 2; return t }\n"
        "}\n",
        NULL, "computed_prop_implicit_single_expr");

    check_swift_src(sdk,
        "import UIKit\n"
        "struct Holder {\n"
        "    var view: UIView { UIStackView() }\n"
        "}\n",
        NULL, "computed_prop_implicit_upcast");

    check_swift_src(sdk,
        "func f() -> String {\n"
        "    var greeting: String { \"hello\" }\n"
        "    return greeting\n"
        "}\n",
        NULL, "computed_prop_local_implicit_expr");

    check_swift_src(sdk,
        "struct Bad {\n"
        "    var x: Int { \"oops\" }\n"
        "}\n",
        "cannot convert return expression", "computed_prop_bad_expr_type");

    check_swift_src(sdk,
        "struct Bad {\n"
        "    var x: Int {\n"
        "        let t = 1\n"
        "        t\n"
        "    }\n"
        "}\n",
        "missing return in computed property", "computed_prop_multistmt_missing_return");

    check_swift_src(sdk,
        "struct Bad {\n"
        "    var x: Int { }\n"
        "}\n",
        "missing return in computed property", "computed_prop_empty_missing_return");

    check_swift_src(sdk,
        "struct Bad {\n"
        "    var x: Int {\n"
        "        get {\n"
        "            let t = 1\n"
        "        }\n"
        "    }\n"
        "}\n",
        "missing return in computed property", "computed_prop_getter_missing_return");

    /* --- Valid var mutations (must NOT falsely emit 'let' errors) --- */
    check_swift_src(sdk,
        "func f() {\n"
        "    var x = 1\n"
        "    x = 2\n"
        "}\n",
        NULL, "mut_local_var");

    check_swift_src(sdk,
        "struct Counter {\n"
        "    var count: Int = 0\n"
        "    mutating func inc() { self.count = self.count + 1 }\n"
        "}\n",
        NULL, "mut_struct_self_in_mutating_func");

    check_swift_src(sdk,
        "struct Observed {\n"
        "    var value: Int = 0 {\n"
        "        willSet { let _ = newValue }\n"
        "        didSet { let _ = oldValue }\n"
        "    }\n"
        "}\n"
        "func f() {\n"
        "    var o = Observed()\n"
        "    o.value = 42\n"
        "}\n",
        NULL, "mut_struct_var_with_willset_and_didset");

    check_swift_src(sdk,
        "struct Wrapper {\n"
        "    var storage: Int = 0\n"
        "    var value: Int {\n"
        "        get { storage }\n"
        "        set { self.storage = newValue }\n"
        "    }\n"
        "}\n"
        "func f() {\n"
        "    var w = Wrapper()\n"
        "    w.value = 7\n"
        "}\n",
        NULL, "mut_struct_computed_setter_self");

    check_swift_src(sdk,
        "struct MixedStatic {\n"
        "    static var count: Int = 0\n"
        "    let count: Int = 1\n"
        "}\n"
        "func f() {\n"
        "    MixedStatic.count = 5\n"
        "}\n",
        NULL, "mut_static_var_same_name_as_instance_let");

    check_swift_src(sdk,
        "let globalVal: Int = 10\n"
        "struct Shadow {\n"
        "    var globalVal: Int = 0\n"
        "    mutating func update() {\n"
        "        globalVal = 20\n"
        "    }\n"
        "}\n",
        NULL, "mut_instance_var_shadows_global_let");

    check_swift_src(sdk,
        "class Box {\n"
        "    var x: Int = 0\n"
        "}\n"
        "func f() {\n"
        "    let b = Box()\n"
        "    b.x = 9\n"
        "}\n",
        NULL, "mut_class_var_on_let_ref");

    check_swift_src(sdk,
        "func inc(_ v: inout Int) { v = v + 1 }\n"
        "func f() { var n = 0; inc(&n) }\n",
        NULL, "mut_inout_param");

    check_swift_src(sdk,
        "func f() {\n"
        "    let x = 1\n"
        "    if true {\n"
        "        var x = 2\n"
        "        x = 3\n"
        "    }\n"
        "    let _ = x\n"
        "}\n",
        NULL, "mut_local_var_shadows_outer_let");

    check_swift_src(sdk,
        "struct ImmInit {\n"
        "    let x: Int\n"
        "    init(x: Int) { self.x = x }\n"
        "}\n",
        NULL, "mut_let_prop_in_init");

    /* --- Genuinely invalid let reassignments (MUST still be rejected) --- */
    check_swift_src(sdk,
        "func f() {\n"
        "    let x = 1\n"
        "    x = 2\n"
        "}\n",
        "is a 'let' constant", "reject_let_reassign");

    check_swift_src(sdk,
        "struct S { var x: Int = 0 }\n"
        "func f() {\n"
        "    let s = S()\n"
        "    s.x = 2\n"
        "}\n",
        "is a 'let' constant", "reject_mut_prop_on_let_struct");

    check_swift_src(sdk,
        "struct S {\n"
        "    var x: Int = 0\n"
        "    func bad() { self.x = 2 }\n"
        "}\n",
        "'self' is immutable", "reject_struct_mut_in_nonmutating_func");

    check_swift_src(sdk,
        "struct S {\n"
        "    let x: Int = 0\n"
        "    mutating func bad() { self.x = 2 }\n"
        "}\n",
        "is a 'let' constant", "reject_struct_let_prop_reassign");

    check_swift_src(sdk,
        "class C { let x: Int = 0 }\n"
        "func f() {\n"
        "    let c = C()\n"
        "    c.x = 2\n"
        "}\n",
        "is a 'let' constant", "reject_class_let_prop_reassign");

    check_swift_src(sdk,
        "func bad(_ v: Int) { v = v + 1 }\n",
        "is a 'let' constant", "reject_non_inout_param_assign");

    check_swift_src(sdk,
        "struct ReadOnly {\n"
        "    var x: Int { get { 1 } }\n"
        "}\n"
        "func f() {\n"
        "    var r = ReadOnly()\n"
        "    r.x = 2\n"
        "}\n",
        "is a 'let' constant", "reject_readonly_computed_prop_assign");
}

int main(int argc, char **argv) {
    const char *sdk_path = (argc > 1) ? argv[1] : "sdk/ios_sim_swift_sdk_full.bin";
    SdkSwiftV2 *sdk = sdk_v2_open(sdk_path);
    CHECK(sdk != NULL, "failed to open RSWK2 at %s", sdk_path);
    if (!sdk) {
        fprintf(stderr, "SUMMARY: pass=%d fail=%d\n", g_pass, g_fail);
        return 1;
    }

    printf("Running Wave-15B test suite with %s (%u ObjC classes)...\n",
           sdk_path, sdk->hdr->nobjc_classes);
    test_objc_cycle_and_depth_guard();
    test_sdk_v2_objc_apis(sdk);
    test_typechecker_wave15b(sdk);

    sdk_v2_close(sdk);
    printf("SUMMARY: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
