#define _POSIX_C_SOURCE 200809L

#include "../sdk/sdk_swift_v2.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_failures = 0;

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL [%s:%d]: ", __FILE__, __LINE__);             \
            fprintf(stderr, __VA_ARGS__);                                      \
            fprintf(stderr, "\n");                                             \
            g_failures++;                                                      \
        }                                                                      \
    } while (0)

static void expect_type(const SdkSwiftV2 *sdk, const char *mod, const char *name,
                        uint32_t expected_kind) {
    const SdkV2Type *t = sdk_v2_find_type(sdk, mod, name);
    CHECK(t != NULL, "missing type %s.%s", mod, name);
    if (t && expected_kind != 0) {
        CHECK(t->kind == expected_kind, "type %s.%s kind=%u expected=%u",
              mod, name, t->kind, expected_kind);
    }
}

static void expect_module(const SdkSwiftV2 *sdk, const char *mod) {
    uint32_t idx = 0;
    const SdkV2Module *m = sdk_v2_find_module(sdk, mod, &idx);
    CHECK(m != NULL, "missing module %s", mod);
}

int main(int argc, char **argv) {
    const char *path = (argc > 1) ? argv[1] : "ios_sim_swift_sdk_full.bin";

    double t_open0 = now_ns();
    SdkSwiftV2 *sdk = sdk_v2_open(path);
    double t_open1 = now_ns();
    CHECK(sdk != NULL, "sdk_v2_open(%s) failed", path);
    if (!sdk) return 1;

    double first_open_ms = (t_open1 - t_open0) / 1e6;

    /* Measure steady-state warm mmap open latency over 50 cycles. */
    double sum_open_ns = 0.0;
    for (int i = 0; i < 50; i++) {
        double a = now_ns();
        SdkSwiftV2 *tmp = sdk_v2_open(path);
        double b = now_ns();
        CHECK(tmp != NULL, "warm open %d failed", i);
        if (tmp) sdk_v2_close(tmp);
        sum_open_ns += (b - a);
    }
    double warm_open_ms = (sum_open_ns / 50.0) / 1e6;

    const SdkV2Header *h = sdk->hdr;
    printf("RSWK2: %s\n", path);
    printf("  SDK:          iPhoneSimulator %s (Swift %s, %s)\n",
           sdk_v2_str(sdk, h->sdk_ver_off),
           sdk_v2_str(sdk, h->swift_ver_off),
           sdk_v2_str(sdk, h->target_off));
    printf("  Counts:       modules=%u reexports=%u types=%u members=%u funcs=%u\n",
           h->nmodules, h->nreexports, h->ntypes, h->nmembers, h->nfuncs);
    printf("  ObjC:         classes=%u props=%u sels=%u abi=%u\n",
           h->nobjc_classes, h->nobjc_props, h->nobjc_sels, h->nabi);
    printf("  File size:    %zu bytes (%.2f MiB), strtab=%u bytes\n",
           sdk->size, (double)sdk->size / (1024.0 * 1024.0), h->strtab_size);
    printf("  Open latency: first=%.4f ms, warm_avg=%.4f ms\n", first_open_ms, warm_open_ms);

    /* Core modules present */
    const char *expected_mods[] = {
        "Swift", "_Concurrency", "Darwin", "Dispatch", "ObjectiveC",
        "Foundation", "CoreFoundation", "CoreGraphics", "QuartzCore",
        "SwiftUI", "SwiftUICore", "UIKit", "Combine", "Observation",
        "CoreLocation", "MapKit", "AVFoundation", "UserNotifications",
        "StoreKit", "SwiftData", "WidgetKit", "ActivityKit", "CryptoKit",
        "Network", "WebKit", "AuthenticationServices", "CoreHaptics",
        "PhotosUI", "UniformTypeIdentifiers", "OSLog", "os",
        "CoreText", "CoreImage",
    };
    for (size_t i = 0; i < sizeof(expected_mods) / sizeof(expected_mods[0]); i++) {
        expect_module(sdk, expected_mods[i]);
    }

    /* Swift & _Concurrency */
    expect_type(sdk, "Swift", "String", SDK_V2_TYPE_STRUCT);
    expect_type(sdk, "Swift", "Int", SDK_V2_TYPE_STRUCT);
    expect_type(sdk, "Swift", "Array", SDK_V2_TYPE_STRUCT);
    expect_type(sdk, "_Concurrency", "Task", SDK_V2_TYPE_STRUCT);
    const SdkV2Member *arr_append = sdk_v2_find_member(sdk, "Swift", "Array", "append");
    CHECK(arr_append != NULL, "missing Swift.Array.append");
    if (arr_append) {
        CHECK((arr_append->flags & SDK_V2_MEM_FLAG_MUTATING) != 0,
              "Swift.Array.append should be mutating");
    }
    const SdkV2Func *fn_min = sdk_v2_find_func(sdk, "Swift", "min");
    CHECK(fn_min != NULL, "missing Swift.min free function");

    /* Foundation */
    expect_type(sdk, "Foundation", "Date", SDK_V2_TYPE_STRUCT);
    expect_type(sdk, "Foundation", "URL", SDK_V2_TYPE_STRUCT);
    expect_type(sdk, "Foundation", "UUID", SDK_V2_TYPE_STRUCT);
    const SdkV2Member *date_now = sdk_v2_find_member(sdk, "Foundation", "Date", "now");
    CHECK(date_now != NULL, "missing Foundation.Date.now");
    const SdkV2Member *url_init = sdk_v2_find_member(sdk, "Foundation", "URL", "init");
    CHECK(url_init != NULL, "missing Foundation.URL.init");

    /* CoreGraphics / CoreFoundation */
    expect_type(sdk, "CoreGraphics", "CGRect", SDK_V2_TYPE_STRUCT);
    expect_type(sdk, "CoreGraphics", "CGPoint", SDK_V2_TYPE_STRUCT);
    expect_type(sdk, "CoreGraphics", "CGSize", SDK_V2_TYPE_STRUCT);
    const SdkV2Type *cgfloat = sdk_v2_find_type(sdk, "CoreFoundation", "CGFloat");
    CHECK(cgfloat != NULL, "missing CoreFoundation.CGFloat");
    if (cgfloat) {
        CHECK(strcmp(sdk_v2_type_orig_module(sdk, cgfloat), "CoreGraphics") == 0,
              "CGFloat orig_mod=%s expected CoreGraphics", sdk_v2_type_orig_module(sdk, cgfloat));
    }

    /* SwiftUI (re-exporting SwiftUICore) */
    expect_type(sdk, "SwiftUI", "View", SDK_V2_TYPE_PROTOCOL);
    expect_type(sdk, "SwiftUI", "Text", SDK_V2_TYPE_STRUCT);
    expect_type(sdk, "SwiftUI", "Button", SDK_V2_TYPE_STRUCT);
    expect_type(sdk, "SwiftUI", "VStack", SDK_V2_TYPE_STRUCT);
    const SdkV2Type *state_t = sdk_v2_find_type(sdk, "SwiftUI", "State");
    CHECK(state_t != NULL, "missing SwiftUI.State");
    if (state_t) {
        CHECK(state_t->kind == SDK_V2_TYPE_STRUCT, "State kind=%u", state_t->kind);
        CHECK((state_t->flags & SDK_V2_TYPE_FLAG_PROPERTY_WRAPPER) != 0,
              "State missing PROPERTY_WRAPPER flag");
        CHECK(strcmp(sdk_v2_type_module(sdk, state_t), "SwiftUICore") == 0,
              "State module=%s expected SwiftUICore", sdk_v2_type_module(sdk, state_t));
        CHECK(strcmp(sdk_v2_type_orig_module(sdk, state_t), "SwiftUI") == 0,
              "State orig_module=%s expected SwiftUI", sdk_v2_type_orig_module(sdk, state_t));
    }
    const SdkV2Member *state_wv = sdk_v2_find_member(sdk, "SwiftUI", "State", "wrappedValue");
    CHECK(state_wv != NULL, "missing SwiftUI.State.wrappedValue");
    const SdkV2Member *state_pv = sdk_v2_find_member(sdk, "SwiftUI", "State", "projectedValue");
    CHECK(state_pv != NULL, "missing SwiftUI.State.projectedValue");

    /* Combine & Observation */
    const SdkV2Type *pub_t = sdk_v2_find_type(sdk, "Combine", "Published");
    CHECK(pub_t != NULL, "missing Combine.Published");
    if (pub_t) {
        CHECK((pub_t->flags & SDK_V2_TYPE_FLAG_PROPERTY_WRAPPER) != 0,
              "Published missing PROPERTY_WRAPPER flag");
    }
    expect_type(sdk, "Observation", "Observable", SDK_V2_TYPE_PROTOCOL);

    /* CoreLocation (CLLocationCoordinate2D via _LocationEssentials header re-export) */
    const SdkV2Type *coord = sdk_v2_find_type(sdk, "CoreLocation", "CLLocationCoordinate2D");
    CHECK(coord != NULL, "missing CoreLocation.CLLocationCoordinate2D");
    expect_type(sdk, "CoreLocation", "CLLocationManager", SDK_V2_TYPE_CLASS);

    /* StoreKit */
    const SdkV2Type *product = sdk_v2_find_type(sdk, "StoreKit", "Product");
    CHECK(product != NULL, "missing StoreKit.Product");
    const SdkV2Type *sub_info = sdk_v2_find_type(sdk, "StoreKit", "Product.SubscriptionInfo");
    CHECK(sub_info != NULL, "missing StoreKit.Product.SubscriptionInfo");
    if (sub_info && product) {
        CHECK(sdk_v2_type_parent(sdk, sub_info) == product,
              "Product.SubscriptionInfo parent pointer mismatch");
    }

    /* ObjC classes, inheritance, properties, and selectors */
    const SdkV2ObjcClass *vc = sdk_v2_find_objc_class(sdk, "UIViewController");
    CHECK(vc != NULL, "missing ObjC class UIViewController");
    if (vc) {
        CHECK((vc->flags & SDK_V2_OBJC_FLAG_TBD_VERIFIED) != 0,
              "UIViewController should be TBD-verified");
        const SdkV2ObjcClass *sup = sdk_v2_objc_superclass(sdk, vc);
        CHECK(sup != NULL && strcmp(sdk_v2_str(sdk, sup->name_off), "UIResponder") == 0,
              "UIViewController superclass=%s expected UIResponder",
              sup ? sdk_v2_str(sdk, sup->name_off) : "(null)");
        const SdkV2ObjcClass *sup2 = sup ? sdk_v2_objc_superclass(sdk, sup) : NULL;
        CHECK(sup2 != NULL && strcmp(sdk_v2_str(sdk, sup2->name_off), "NSObject") == 0,
              "UIResponder superclass=%s expected NSObject",
              sup2 ? sdk_v2_str(sdk, sup2->name_off) : "(null)");
    }

    const SdkV2ObjcSel *vdl = sdk_v2_find_objc_class_selector(sdk, "UIViewController", "viewDidLoad", false);
    CHECK(vdl != NULL, "missing UIViewController -viewDidLoad");
    size_t vdl_count = 0;
    const uint32_t *vdl_hits = sdk_v2_find_objc_selectors(sdk, "viewDidLoad", &vdl_count);
    CHECK(vdl_hits != NULL && vdl_count >= 1, "global selector lookup viewDidLoad failed");

    const SdkV2ObjcProp *view_prop = sdk_v2_find_objc_prop(sdk, "UIViewController", "view", false);
    CHECK(view_prop != NULL, "missing UIViewController.view property");
    const SdkV2ObjcProp *uiview_frame = sdk_v2_find_objc_prop(sdk, "UIView", "frame", false);
    CHECK(uiview_frame != NULL, "missing UIView.frame property");
    const SdkV2ObjcSel *uiview_layout = sdk_v2_find_objc_class_selector(sdk, "UIView", "layoutSubviews", false);
    CHECK(uiview_layout != NULL, "missing UIView -layoutSubviews");
    /* Verify superclass selector inheritance walk */
    const SdkV2ObjcSel *vc_inherited_init = sdk_v2_find_objc_class_selector(sdk, "UIViewController", "init", true);
    CHECK(vc_inherited_init != NULL, "missing inherited init on UIViewController");

    /* UIKit Swift type table also holds UIViewController */
    expect_type(sdk, "UIKit", "UIViewController", SDK_V2_TYPE_CLASS);

    /* ABI checks */
    const SdkV2AbiEntry *abi_state = sdk_v2_find_abi(sdk, "SwiftUI.State.accessor");
    CHECK(abi_state != NULL && abi_state->verified == 1,
          "SwiftUI.State.accessor missing or unverified");
    const SdkV2AbiEntry *abi_date = sdk_v2_find_abi(sdk, "Foundation.Date.accessor");
    CHECK(abi_date != NULL && abi_date->verified == 1,
          "Foundation.Date.accessor missing or unverified");

    /* Negative lookup checks */
    CHECK(sdk_v2_find_type(sdk, "SwiftUI", "NoSuchTypeXYZ_999") == NULL, "negative type hit");
    CHECK(sdk_v2_find_member(sdk, "Swift", "String", "noSuchMemberXYZ") == NULL, "negative member hit");
    CHECK(sdk_v2_find_objc_class(sdk, "NoSuchObjcClassXYZ") == NULL, "negative objc class hit");
    CHECK(sdk_v2_find_objc_class_selector(sdk, "UIViewController", "noSuchSelXYZ:", true) == NULL,
          "negative objc selector hit");

    /* Sample printout for visual sanity */
    if (vdl) printf("  Sample sel:   UIViewController %s\n", sdk_v2_str(sdk, vdl->sig_off));
    if (arr_append) printf("  Sample mem:   Swift.Array.append %s\n", sdk_v2_str(sdk, arr_append->sig_off));
    if (state_wv) printf("  Sample mem:   SwiftUI.State.wrappedValue : %s (orig_mod=%s)\n",
                         sdk_v2_str(sdk, state_wv->sig_off),
                         state_t ? sdk_v2_type_orig_module(sdk, state_t) : "");

    /* Lookup latency benchmark (200,000 mixed O(1) queries). */
    const int iters = 20000;
    volatile uint64_t sink = 0;
    double b0 = now_ns();
    for (int i = 0; i < iters; i++) {
        sink += (uintptr_t)sdk_v2_find_type(sdk, "SwiftUI", "State");
        sink += (uintptr_t)sdk_v2_find_type(sdk, "Foundation", "Date");
        sink += (uintptr_t)sdk_v2_find_type(sdk, "Foundation", "URL");
        sink += (uintptr_t)sdk_v2_find_type(sdk, "CoreGraphics", "CGRect");
        sink += (uintptr_t)sdk_v2_find_type(sdk, "Combine", "Published");
        sink += (uintptr_t)sdk_v2_find_type(sdk, "Observation", "Observable");
        sink += (uintptr_t)sdk_v2_find_type(sdk, "StoreKit", "Product");
        sink += (uintptr_t)sdk_v2_find_member(sdk, "Swift", "Array", "append");
        sink += (uintptr_t)sdk_v2_find_objc_class(sdk, "UIViewController");
        sink += (uintptr_t)sdk_v2_find_objc_class_selector(sdk, "UIViewController", "viewDidLoad", false);
    }
    double b1 = now_ns();
    double total_lookups = (double)iters * 10.0;
    double avg_lookup_ns = (b1 - b0) / total_lookups;
    printf("  Lookup bench: %.1f ns/lookup (%.0f lookups, sink=0x%llx)\n",
           avg_lookup_ns, total_lookups, (unsigned long long)(sink & 0xFFFF));

    /* Check direct (non-reexport) lookup latency separately */
    double d0 = now_ns();
    for (int i = 0; i < iters; i++) {
        sink += (uintptr_t)sdk_v2_find_type(sdk, "SwiftUICore", "State");
        sink += (uintptr_t)sdk_v2_find_type(sdk, "Foundation", "Date");
        sink += (uintptr_t)sdk_v2_find_type(sdk, "Foundation", "URL");
        sink += (uintptr_t)sdk_v2_find_type(sdk, "CoreGraphics", "CGRect");
        sink += (uintptr_t)sdk_v2_find_type(sdk, "Combine", "Published");
        sink += (uintptr_t)sdk_v2_find_type(sdk, "Observation", "Observable");
        sink += (uintptr_t)sdk_v2_find_type(sdk, "StoreKit", "Product");
        sink += (uintptr_t)sdk_v2_find_member(sdk, "Swift", "Array", "append");
        sink += (uintptr_t)sdk_v2_find_objc_class(sdk, "UIViewController");
        sink += (uintptr_t)sdk_v2_find_objc_class_selector(sdk, "UIViewController", "viewDidLoad", false);
    }
    double d1 = now_ns();
    printf("  Direct bench: %.1f ns/lookup (%.0f lookups, sink=0x%llx)\n",
           (d1 - d0) / total_lookups, total_lookups, (unsigned long long)(sink & 0xFFFF));

    sdk_v2_close(sdk);

    if (g_failures == 0) {
        printf("PASS: all Wave-6A checks succeeded.\n");
        return 0;
    }
    fprintf(stderr, "FAILED: %d check(s) failed.\n", g_failures);
    return 1;
}
