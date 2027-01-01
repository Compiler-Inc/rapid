#define _POSIX_C_SOURCE 200809L

#include "../sdk/sdk_swift_v2.h"
#include "../src/arena.h"
#include "../src/parser.h"
#include "../src/swift_header_emit.h"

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

static const char *kSampleSwift =
    "import Foundation\n"
    "import UIKit\n"
    "import CoreGraphics\n"
    "import CoreLocation\n"
    "\n"
    "struct PureValue {\n"
    "    var x: Int\n"
    "    var y: Int\n"
    "}\n"
    "\n"
    "@objc enum SampleStatus: Int {\n"
    "    case unknown = -1\n"
    "    case idle = 0\n"
    "    case running\n"
    "    case finished = 10\n"
    "}\n"
    "\n"
    "@frozen @objc enum SampleDirection: UInt8 {\n"
    "    case north = 0\n"
    "    case south\n"
    "    case east\n"
    "    case west\n"
    "}\n"
    "\n"
    "@objc protocol SampleDelegate: AnyObject {\n"
    "    var isActive: Bool { get }\n"
    "    func didUpdate(count: Int, label: String?)\n"
    "    @objc optional func didFail(reason: String)\n"
    "}\n"
    "\n"
    "@objc class BaseItem: NSObject {\n"
    "    let identifier: String\n"
    "    var count: Int = 0\n"
    "    var flags: UInt = 0\n"
    "    var enabled: Bool = true\n"
    "    var ratio: Double = 1.0\n"
    "    var weight: Float = 0.5\n"
    "    var spacing: CGFloat = 8.0\n"
    "    var title: String = \"\"\n"
    "    var subtitle: String?\n"
    "    var tags: [String] = []\n"
    "    var metadata: [String: Int] = [:]\n"
    "    var createdAt: Date = Date()\n"
    "    var homepage: URL?\n"
    "    var payload: Data = Data()\n"
    "    var status: SampleStatus = .idle\n"
    "    var direction: SampleDirection = .north\n"
    "    var coord: CLLocationCoordinate2D = CLLocationCoordinate2D()\n"
    "    weak var delegate: SampleDelegate?\n"
    "    static var defaultTag: String = \"none\"\n"
    "    var completion: ((Bool, String?) -> Void)?\n"
    "    private var hiddenSecret: Int = 42\n"
    "    @nonobjc var swiftOnlyTuple: (Int, Int) = (0, 0)\n"
    "\n"
    "    override init() {\n"
    "        self.identifier = \"default\"\n"
    "        super.init()\n"
    "    }\n"
    "\n"
    "    init(identifier: String, count: Int) {\n"
    "        self.identifier = identifier\n"
    "        self.count = count\n"
    "        super.init()\n"
    "    }\n"
    "\n"
    "    func reset() {}\n"
    "    func format(prefix: String, uppercase: Bool) -> String { return prefix }\n"
    "    func compute(_ value: Int) -> Double { return Double(value) }\n"
    "    func validate() throws {}\n"
    "    func fetchData(name: String) throws -> Data { return Data() }\n"
    "    func newToken() -> String { return \"tok\" }\n"
    "    static func sharedVersion() -> Int { return 1 }\n"
    "    @nonobjc func internalHelper() {}\n"
    "    private func privateHelper() {}\n"
    "}\n"
    "\n"
    "class SubItem: BaseItem {\n"
    "    var extraScore: Double = 0.0\n"
    "    func summary() -> String? { return nil }\n"
    "}\n"
    "\n"
    "@objc(W8DCustomView) class CustomView: UIView, SampleDelegate {\n"
    "    @IBOutlet weak var headerLabel: UILabel?\n"
    "    var tint: UIColor?\n"
    "    var contentInsets: UIEdgeInsets = .zero\n"
    "    var isActive: Bool { return true }\n"
    "    var boxFrame: CGRect = .zero\n"
    "    var boxOrigin: CGPoint = .zero\n"
    "    var boxSize: CGSize = .zero\n"
    "\n"
    "    override init(frame: CGRect) {\n"
    "        super.init(frame: frame)\n"
    "    }\n"
    "\n"
    "    required init?(coder: NSCoder) {\n"
    "        super.init(coder: coder)\n"
    "    }\n"
    "\n"
    "    func didUpdate(count: Int, label: String?) {}\n"
    "    @IBAction func handleTap(_ sender: Any) {}\n"
    "}\n"
    "\n"
    "class SampleViewController: UIViewController {\n"
    "    var primaryView: CustomView?\n"
    "    override func viewDidLoad() {\n"
    "        super.viewDidLoad()\n"
    "    }\n"
    "}\n"
    "\n"
    "@objc extension CustomView {\n"
    "    func applyPadding(top: CGFloat, bottom: CGFloat) {}\n"
    "}\n";

static int test_layouts(const SdkSwiftV2 *sdk, const char *dump_path) {
    uint32_t nlayouts = sdk_v2_layout_count(sdk);
    printf("RSWK2 layouts: count=%u\n", nlayouts);
    CHECK(nlayouts >= 60u, "expected >= 60 empirical layouts, got %u", nlayouts);

    /* Core spot-checks (size/align/stride/pod/resilient/ref) */
    SdkV2Layout ly;
    CHECK(sdk_v2_find_layout(sdk, "Swift", "Int", &ly), "missing Swift.Int layout");
    if (sdk_v2_find_layout(sdk, "Swift", "Int", &ly)) {
        CHECK(ly.size == 8 && ly.align == 8 && ly.stride == 8 && ly.is_pod == 1 && ly.is_resilient == 0,
              "unexpected Swift.Int layout: size=%u align=%u stride=%u pod=%u res=%u",
              ly.size, ly.align, ly.stride, ly.is_pod, ly.is_resilient);
    }

    CHECK(sdk_v2_find_layout(sdk, "Swift", "Bool", &ly), "missing Swift.Bool layout");
    CHECK(sdk_v2_find_layout(sdk, "Swift", "String", &ly), "missing Swift.String layout");
    CHECK(sdk_v2_find_layout(sdk, "Swift", "Range<Int>", &ly), "missing Swift.Range<Int> layout");
    CHECK(sdk_v2_find_layout(sdk, "Swift", "ClosedRange<Int>", &ly), "missing Swift.ClosedRange<Int> layout");
    CHECK(sdk_v2_find_layout(sdk, "Swift", "Duration", &ly), "missing Swift.Duration layout");
    CHECK(sdk_v2_find_layout(sdk, "Swift", "AnyHashable", &ly), "missing Swift.AnyHashable layout");

    CHECK(sdk_v2_find_layout(sdk, "Foundation", "Date", &ly), "missing Foundation.Date layout");
    CHECK(sdk_v2_find_layout(sdk, "Foundation", "UUID", &ly), "missing Foundation.UUID layout");
    CHECK(sdk_v2_find_layout(sdk, "Foundation", "URL", &ly), "missing Foundation.URL layout");
    CHECK(sdk_v2_find_layout(sdk, "Foundation", "Data", &ly), "missing Foundation.Data layout");
    CHECK(sdk_v2_find_layout(sdk, "Foundation", "CGFloat", &ly), "missing Foundation.CGFloat layout");
    CHECK(sdk_v2_find_layout(sdk, "Foundation", "TimeInterval", &ly), "missing Foundation.TimeInterval layout");
    CHECK(sdk_v2_find_layout(sdk, "Foundation", "NSRange", &ly), "missing Foundation.NSRange layout");

    CHECK(sdk_v2_find_layout(sdk, "CoreGraphics", "CGRect", &ly), "missing CoreGraphics.CGRect layout");
    CHECK(sdk_v2_find_layout(sdk, "QuartzCore", "CATransform3D", &ly), "missing QuartzCore.CATransform3D layout");
    CHECK(sdk_v2_find_layout(sdk, "CoreLocation", "CLLocationCoordinate2D", &ly),
          "missing CoreLocation.CLLocationCoordinate2D layout");
    CHECK(sdk_v2_find_layout(sdk, "MapKit", "MKMapRect", &ly), "missing MapKit.MKMapRect layout");

    SdkV2Layout color_ui, color_core;
    bool has_color_ui = sdk_v2_find_layout(sdk, "SwiftUI", "Color", &color_ui);
    bool has_color_core = sdk_v2_find_layout(sdk, "SwiftUICore", "Color", &color_core);
    CHECK(has_color_ui, "missing SwiftUI.Color layout");
    CHECK(has_color_core, "missing SwiftUICore.Color layout via type_idx fallback");
    if (has_color_ui && has_color_core) {
        CHECK(color_ui.size == color_core.size && color_ui.align == color_core.align &&
              color_ui.stride == color_core.stride && color_ui.is_pod == color_core.is_pod,
              "SwiftUI.Color and SwiftUICore.Color layouts differ");
    }

    CHECK(sdk_v2_find_layout(sdk, "Dispatch", "DispatchTime", &ly), "missing Dispatch.DispatchTime layout");
    CHECK(sdk_v2_find_layout(sdk, "Combine", "AnyCancellable", &ly), "missing Combine.AnyCancellable layout");
    CHECK(sdk_v2_find_layout(sdk, "Observation", "ObservationRegistrar", &ly),
          "missing Observation.ObservationRegistrar layout");

    SdkV2Layout uicolor;
    CHECK(sdk_v2_find_layout(sdk, "UIKit", "UIColor", &uicolor), "missing UIKit.UIColor layout");
    if (sdk_v2_find_layout(sdk, "UIKit", "UIColor", &uicolor)) {
        CHECK(uicolor.size == 8 && uicolor.align == 8 && uicolor.stride == 8 &&
              uicolor.is_pod == 0 && (uicolor.flags & SDK_V2_LAYOUT_FLAG_REFERENCE) != 0,
              "unexpected UIColor layout: size=%u align=%u stride=%u pod=%u flags=0x%x",
              uicolor.size, uicolor.align, uicolor.stride, uicolor.is_pod, uicolor.flags);
    }

    /* Verify sdk_v2_type_layout works for every linked entry and matches sdk_v2_find_layout */
    uint32_t linked_checked = 0;
    for (uint32_t i = 0; i < nlayouts; i++) {
        const SdkV2Layout *e = sdk_v2_layout_at(sdk, i);
        CHECK(e != NULL, "layout_at(%u) returned NULL", i);
        if (!e) continue;
        CHECK(e->size > 0 && e->align > 0 && e->stride >= e->size,
              "invalid layout metrics for %s", sdk_v2_str(sdk, e->name_off));
        if (e->type_idx != SDK_V2_EMPTY_SLOT) {
            SdkV2Layout by_idx;
            CHECK(sdk_v2_type_layout(sdk, e->type_idx, &by_idx),
                  "sdk_v2_type_layout failed for %s (type_idx=%u)",
                  sdk_v2_str(sdk, e->name_off), e->type_idx);
            CHECK(by_idx.size == e->size && by_idx.align == e->align &&
                  by_idx.stride == e->stride && by_idx.is_pod == e->is_pod &&
                  by_idx.is_resilient == e->is_resilient,
                  "type_layout mismatch for %s", sdk_v2_str(sdk, e->name_off));
            linked_checked++;
        }
    }
    printf("  Linked type_idx checks passed: %u/%u\n", linked_checked, nlayouts);

    /* Negative lookups */
    CHECK(!sdk_v2_find_layout(sdk, "Swift", "NoSuchTypeXYZ_999", &ly), "negative find_layout hit");
    CHECK(!sdk_v2_type_layout(sdk, SDK_V2_EMPTY_SLOT, &ly), "negative type_layout(EMPTY_SLOT) hit");
    CHECK(!sdk_v2_type_layout(sdk, sdk->hdr->ntypes + 100u, &ly), "negative type_layout(oob) hit");

    /* Lookup latency benchmark */
    const int iters = 50000;
    volatile uint64_t sink = 0;
    double t0 = now_ns();
    for (int i = 0; i < iters; i++) {
        SdkV2Layout tmp;
        if (sdk_v2_find_layout(sdk, "Foundation", "Date", &tmp)) sink += tmp.size;
        if (sdk_v2_find_layout(sdk, "SwiftUI", "Color", &tmp)) sink += tmp.size;
        if (sdk_v2_find_layout(sdk, "CoreGraphics", "CGRect", &tmp)) sink += tmp.size;
        if (sdk_v2_find_layout(sdk, "UIKit", "UIColor", &tmp)) sink += tmp.size;
    }
    double t1 = now_ns();
    printf("  Layout lookup bench: %.1f ns/lookup (sink=%llu)\n",
           (t1 - t0) / ((double)iters * 4.0), (unsigned long long)(sink & 0xFFFF));

    if (dump_path) {
        FILE *fp = fopen(dump_path, "wb");
        CHECK(fp != NULL, "failed to open dump path %s", dump_path);
        if (fp) {
            for (uint32_t i = 0; i < nlayouts; i++) {
                const SdkV2Layout *e = sdk_v2_layout_at(sdk, i);
                const char *mod_name = sdk_v2_str(sdk, sdk->modules[e->mod_idx].name_off);
                const char *type_name = sdk_v2_str(sdk, e->name_off);
                fprintf(fp, "%s\t%s\t%u\t%u\t%u\t%u\t%u\t%u\t%u\n",
                        mod_name, type_name, e->size, e->align, e->stride,
                        e->is_pod, e->is_resilient,
                        (e->flags & SDK_V2_LAYOUT_FLAG_EXTRA_INHAB) ? 1u : 0u,
                        (e->flags & SDK_V2_LAYOUT_FLAG_REFERENCE) ? 1u : 0u);
            }
            fclose(fp);
        }
    }
    return 0;
}

static void test_header_emit(const SdkSwiftV2 *sdk, const char *emit_path) {
    Arena arena;
    arena_init(&arena, 65536u);
    ParseResult pr;
    SourceFile *sf = parse_source_file(&arena, kSampleSwift, (uint32_t)strlen(kSampleSwift), &pr);
    CHECK(sf != NULL && pr.ok, "parse_source_file failed: errors=%u", pr.error_count);
    if (!sf) {
        arena_free(&arena);
        return;
    }

    SwiftHeaderEmitOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "Wave8DSample";
    opts.strict_objc_members = false;
    opts.emit_timestamp_comment = false;
    opts.sdk = sdk;

    char *hdr = NULL;
    size_t hdr_len = 0;
    CHECK(swift_header_emit_buf(sf, &opts, &hdr, &hdr_len), "swift_header_emit_buf failed");
    if (hdr) {
        CHECK(strstr(hdr, "typedef SWIFT_ENUM(NSInteger, SampleStatus, open)") != NULL,
              "missing SampleStatus SWIFT_ENUM");
        CHECK(strstr(hdr, "SampleStatusUnknown = -1,") != NULL, "missing SampleStatusUnknown = -1");
        CHECK(strstr(hdr, "SampleStatusRunning = 1,") != NULL, "missing SampleStatusRunning = 1");
        CHECK(strstr(hdr, "typedef SWIFT_ENUM(uint8_t, SampleDirection, closed)") != NULL,
              "missing SampleDirection closed UInt8 enum");
        CHECK(strstr(hdr, "@protocol SampleDelegate") != NULL, "missing @protocol SampleDelegate");
        CHECK(strstr(hdr, "@optional\n- (void)didFailWithReason:(NSString * _Nonnull)reason;") != NULL,
              "missing @optional didFailWithReason:");
        CHECK(strstr(hdr, "SWIFT_CLASS(\"_TtC12Wave8DSample8BaseItem\")") != NULL,
              "missing BaseItem SWIFT_CLASS");
        CHECK(strstr(hdr, "@interface BaseItem : NSObject") != NULL, "missing BaseItem interface");
        CHECK(strstr(hdr, "NSInteger count;") != NULL, "missing NSInteger count");
        CHECK(strstr(hdr, "NSUInteger flags;") != NULL, "missing NSUInteger flags");
        CHECK(strstr(hdr, "BOOL enabled;") != NULL, "missing BOOL enabled");
        CHECK(strstr(hdr, "double ratio;") != NULL, "missing double ratio");
        CHECK(strstr(hdr, "float weight;") != NULL, "missing float weight");
        CHECK(strstr(hdr, "CGFloat spacing;") != NULL, "missing CGFloat spacing");
        CHECK(strstr(hdr, "NSString * _Nonnull title;") != NULL, "missing NSString * _Nonnull title");
        CHECK(strstr(hdr, "NSString * _Nullable subtitle;") != NULL, "missing NSString * _Nullable subtitle");
        CHECK(strstr(hdr, "NSArray * _Nonnull tags;") != NULL, "missing NSArray * _Nonnull tags");
        CHECK(strstr(hdr, "NSDictionary * _Nonnull metadata;") != NULL, "missing NSDictionary metadata");
        CHECK(strstr(hdr, "id<SampleDelegate> _Nullable delegate;") != NULL, "missing weak delegate");
        CHECK(strstr(hdr, "- (void)reset;") != NULL, "missing - (void)reset;");
        CHECK(strstr(hdr, "- (BOOL)validateAndReturnError:(NSError * _Nullable * _Nullable)error;") != NULL,
              "missing throwing validateAndReturnError:");
        CHECK(strstr(hdr, "SWIFT_METHOD_FAMILY(none)") != NULL, "missing SWIFT_METHOD_FAMILY(none)");
        CHECK(strstr(hdr, "+ (NSInteger)sharedVersion;") != NULL, "missing class method sharedVersion");
        CHECK(strstr(hdr, "SWIFT_CLASS_NAMED(\"CustomView\")\n@interface W8DCustomView : UIView <SampleDelegate>") != NULL,
              "missing W8DCustomView custom objc name");
        CHECK(strstr(hdr, "@interface SampleViewController : UIViewController") != NULL,
              "missing SampleViewController");
        CHECK(strstr(hdr, "@interface SubItem : BaseItem") != NULL, "missing SubItem : BaseItem");
        CHECK(strstr(hdr, "@interface W8DCustomView (SWIFT_EXTENSION(Wave8DSample))") != NULL,
              "missing CustomView SWIFT_EXTENSION");
        CHECK(strstr(hdr, "OBJC_DESIGNATED_INITIALIZER") != NULL, "missing OBJC_DESIGNATED_INITIALIZER");
        CHECK(strstr(hdr, "PureValue") == NULL, "PureValue struct must not appear in -Swift.h");
        CHECK(strstr(hdr, "hiddenSecret") == NULL, "private property must not appear in -Swift.h");
        CHECK(strstr(hdr, "swiftOnlyTuple") == NULL, "@nonobjc property must not appear in -Swift.h");
        CHECK(strstr(hdr, "internalHelper") == NULL, "@nonobjc method must not appear in -Swift.h");
        CHECK(strstr(hdr, "privateHelper") == NULL, "private method must not appear in -Swift.h");
        CHECK(strstr(hdr, "CLLocationCoordinate2D") != NULL, "missing CLLocationCoordinate2D");
        CHECK(strstr(hdr, "#import <CoreLocation/CoreLocation.h>") != NULL, "missing CoreLocation import");
        CHECK(strstr(hdr, "#import <UIKit/UIKit.h>") != NULL, "missing UIKit import");

        /* Topological ordering check: BaseItem before SubItem */
        const char *p_base = strstr(hdr, "@interface BaseItem :");
        const char *p_sub = strstr(hdr, "@interface SubItem :");
        CHECK(p_base && p_sub && p_base < p_sub, "BaseItem must be emitted before SubItem");

        printf("Generated Wave8DSample-Swift.h: %zu bytes\n", hdr_len);
        free(hdr);
    }

    if (emit_path) {
        CHECK(swift_header_emit_file(sf, &opts, emit_path), "swift_header_emit_file failed");
    }

    /* Header emission latency benchmark (target < 0.5 ms) */
    const int iters = 1000;
    volatile size_t sink = 0;
    double t0 = now_ns();
    for (int i = 0; i < iters; i++) {
        char *b = NULL;
        size_t l = 0;
        if (swift_header_emit_buf(sf, &opts, &b, &l)) {
            sink += l;
            free(b);
        }
    }
    double t1 = now_ns();
    double avg_ms = ((t1 - t0) / (double)iters) / 1e6;
    printf("Header emit bench: %.4f ms/emit (%d iters, sink=%zu)\n", avg_ms, iters, sink);
    CHECK(avg_ms < 0.5, "header emit latency %.4f ms exceeded 0.5 ms budget", avg_ms);

    arena_free(&arena);
}

int main(int argc, char **argv) {
    const char *sdk_path = NULL;
    const char *dump_path = NULL;
    const char *emit_path = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--sdk") == 0 && i + 1 < argc) {
            sdk_path = argv[++i];
        } else if (strcmp(argv[i], "--dump-layouts") == 0 && i + 1 < argc) {
            dump_path = argv[++i];
        } else if (strcmp(argv[i], "--emit-header") == 0 && i + 1 < argc) {
            emit_path = argv[++i];
        } else if (!sdk_path) {
            sdk_path = argv[i];
        }
    }
    if (!sdk_path) sdk_path = "sdk/ios_sim_swift_sdk_full.bin";

    SdkSwiftV2 *sdk = sdk_v2_open(sdk_path);
    CHECK(sdk != NULL, "sdk_v2_open(%s) failed", sdk_path);
    if (!sdk) return 1;

    CHECK(sdk->size < 12u * 1024u * 1024u, "RSWK2 size %zu >= 12 MiB", sdk->size);
    printf("RSWK2 size: %zu bytes (%.2f MiB)\n", sdk->size, (double)sdk->size / (1024.0 * 1024.0));

    test_layouts(sdk, dump_path);
    test_header_emit(sdk, emit_path);

    sdk_v2_close(sdk);

    if (g_failures == 0) {
        printf("PASS: all Wave-8D C checks succeeded.\n");
        return 0;
    }
    fprintf(stderr, "FAILED: %d check(s) failed.\n", g_failures);
    return 1;
}
