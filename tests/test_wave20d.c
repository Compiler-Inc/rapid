/*
 * test_wave20d.c — Verification suite for Wave-20D swiftui_dsl improvements.
 *
 * Tests:
 *   1. Helper computed properties inside View structs:
 *      - private var helperView: some View (with & without @ViewBuilder, self.helper,
 *        chained modifiers, nested helpers within depth 8)
 *      - private var helperProp: String / Int / Bool / Double / CGFloat / Color
 *        (Text, string interpolation, navigationTitle, foregroundStyle, tint, fill,
 *        interactiveDismissDisabled, standalone Color view)
 *      - Clean rejection of recursive helper views, recursive scalar helpers,
 *        nesting depth > 8, external cross-view private & non-private helper refs
 *   2. Common stored-property & @State default expressions:
 *      - .zero (CGFloat, Double, CGPoint, CGSize, CGRect)
 *      - .clear / Color.clear (stored & @State)
 *      - [] ([String], [Int], [Identifiable], Set<String> — stored & @State)
 *      - [:] ([String: String], [String: Int] — stored & @State)
 *      - UUID(), Date(), Date.now (stored & @State, plus optional variants)
 *      - Color.* (stored & @State)
 *      - local enum .case & Enum.case (stored & @State)
 *      - memberwise local Identifiable struct default & 0-arg external struct default
 *   3. New presentation/layout modifiers (all verified against iOS 27.3 TBDs):
 *      - .presentationDetents([.medium, .large]) & .height/.fraction
 *      - .presentationDragIndicator(.visible / .hidden / .automatic)
 *      - .interactiveDismissDisabled(_:) (0-arg, literal, prop, !prop, bool helper)
 *      - .safeAreaInset(edge:alignment:spacing:content:) (.top/.bottom/.leading/.trailing)
 *   4. Hard symbol invariants: 0 empty "" symbols, 0 fabricated Observation.*
 *      symbols, 0 bogus 3__C symbols; DECL_INIT and non-empty DECL_EXTENSION
 *      cleanly rejected.
 */
#include "../swiftui/swiftui_dsl.h"

#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "swiftui_refused.h"

static int g_pass = 0;
static int g_fail = 0;

static void write_tmp(const char *path, const char *src) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror("fopen"); exit(2); }
    fputs(src, f);
    fclose(f);
}

static uint8_t *slurp_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf); fclose(f); return NULL;
    }
    buf[sz] = 0;
    fclose(f);
    if (out_len) *out_len = (size_t)sz;
    return buf;
}

typedef struct {
    char **names;
    int count;
    int empty_count;
    int obs_count;
    int bogus_3c_count;
} SymList;

static void free_syms(SymList *sl) {
    for (int i = 0; i < sl->count; i++) free(sl->names[i]);
    free(sl->names);
    memset(sl, 0, sizeof(*sl));
}

static bool read_macho_syms(const char *path, SymList *out) {
    memset(out, 0, sizeof(*out));
    size_t len = 0;
    uint8_t *buf = slurp_file(path, &len);
    if (!buf || len < sizeof(struct mach_header_64)) { free(buf); return false; }
    const struct mach_header_64 *mh = (const struct mach_header_64 *)buf;
    if (mh->magic != MH_MAGIC_64) { free(buf); return false; }
    const uint8_t *p = buf + sizeof(*mh);
    const struct symtab_command *st = NULL;
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmd == LC_SYMTAB) st = (const struct symtab_command *)p;
        p += lc->cmdsize;
    }
    if (!st) { free(buf); return false; }
    const struct nlist_64 *nl = (const struct nlist_64 *)(buf + st->symoff);
    const char *strtab = (const char *)(buf + st->stroff);
    out->names = (char **)calloc(st->nsyms, sizeof(char *));
    for (uint32_t i = 0; i < st->nsyms; i++) {
        const char *nm = strtab + nl[i].n_un.n_strx;
        if (!nm[0]) {
            out->empty_count++;
        } else {
            if (strstr(nm, "Observation") != NULL) out->obs_count++;
            if (strstr(nm, "3__C") != NULL) out->bogus_3c_count++;
        }
        out->names[out->count++] = strdup(nm);
    }
    free(buf);
    return true;
}

static bool has_sym(const SymList *sl, const char *needle) {
    for (int i = 0; i < sl->count; i++) {
        if (strcmp(sl->names[i], needle) == 0) return true;
    }
    return false;
}

static bool has_sym_substr(const SymList *sl, const char *sub) {
    for (int i = 0; i < sl->count; i++) {
        if (strstr(sl->names[i], sub) != NULL) return true;
    }
    return false;
}

static SdOptions default_opts(void) {
    SdOptions o;
    memset(&o, 0, sizeof(o));
    o.minos_ver = sd_ver(26, 0, 0);
    o.sdk_ver = sd_ver(27, 3, 0);
    o.module_name = "W20DMod";
    o.emit_views = true;
    o.emit_app = false;
    return o;
}

/* The lowering has learned to read these files, but not to translate all of them. They must not reach it. */
static void expect_refused(const char *name, const char *src) {
    char why[256];
    bool ok = swiftui_source_is_refused(src, why, sizeof(why)) && strncmp(why, "unproven", 8) == 0;
    printf("%s [%s]%s%s\n", ok ? "PASS" : "FAIL", name, ok ? " refused: " : ": not refused ", why);
    if (ok) g_pass++; else g_fail++;
}

static void expect_reject(const char *name, const char *src, const char *err_substr) {
    char sw[128], obj[128], err[512] = {0};
    snprintf(sw, sizeof(sw), "w20d_%s.swift", name);
    snprintf(obj, sizeof(obj), "w20d_%s.o", name);
    write_tmp(sw, src);
    SdOptions opts = default_opts();
    bool ok = sd_compile_file_to_obj(sw, obj, &opts, err, sizeof(err));
    unlink(sw);
    unlink(obj);
    if (ok) {
        fprintf(stderr, "FAIL [%s]: expected rejection, but compiled OK\n", name);
        g_fail++;
    } else if (err_substr && strstr(err, err_substr) == NULL) {
        fprintf(stderr, "FAIL [%s]: rejected with '%s' (expected substring '%s')\n", name, err, err_substr);
        g_fail++;
    } else {
        printf("PASS [%s] (rejected: %s)\n", name, err);
        g_pass++;
    }
}

static void expect_compile_and_syms_ex(const char *name, const char *src,
                                       const SdOptions *opts,
                                       const char *const *req_syms, int nreq,
                                       const char *const *forbid_syms, int nforbid) {
    char sw[128], obj[128], err[512] = {0};
    snprintf(sw, sizeof(sw), "w20d_%s.swift", name);
    snprintf(obj, sizeof(obj), "w20d_%s.o", name);
    write_tmp(sw, src);
    bool ok = sd_compile_file_to_obj(sw, obj, opts, err, sizeof(err));
    unlink(sw);
    if (!ok) {
        fprintf(stderr, "FAIL [%s]: compile error: %s\n", name, err);
        unlink(obj);
        g_fail++;
        return;
    }
    SymList sl;
    if (!read_macho_syms(obj, &sl)) {
        fprintf(stderr, "FAIL [%s]: unreadable Mach-O\n", name);
        unlink(obj);
        g_fail++;
        return;
    }
    bool good = true;
    if (sl.empty_count != 0) {
        fprintf(stderr, "FAIL [%s]: found %d empty symbols\n", name, sl.empty_count);
        good = false;
    }
    if (sl.obs_count != 0) {
        fprintf(stderr, "FAIL [%s]: found %d fabricated Observation.* symbols\n", name, sl.obs_count);
        good = false;
    }
    if (sl.bogus_3c_count != 0) {
        fprintf(stderr, "FAIL [%s]: found %d bogus 3__C symbols\n", name, sl.bogus_3c_count);
        good = false;
    }
    for (int i = 0; i < nreq; i++) {
        if (!has_sym(&sl, req_syms[i])) {
            fprintf(stderr, "FAIL [%s]: missing symbol %s\n", name, req_syms[i]);
            good = false;
        }
    }
    for (int i = 0; i < nforbid; i++) {
        if (has_sym_substr(&sl, forbid_syms[i])) {
            fprintf(stderr, "FAIL [%s]: forbidden symbol substring '%s'\n", name, forbid_syms[i]);
            good = false;
        }
    }
    free_syms(&sl);
    unlink(obj);
    if (good) {
        printf("PASS [%s]\n", name);
        g_pass++;
    } else {
        g_fail++;
    }
}

static void expect_compile_and_syms(const char *name, const char *src,
                                    const char *const *req_syms, int nreq) {
    SdOptions opts = default_opts();
    expect_compile_and_syms_ex(name, src, &opts, req_syms, nreq, NULL, 0);
}

int main(void) {
    /* 1. Helper private var some View (with & without @ViewBuilder) + scalar/Color helpers */
    {
        const char *src =
            "import SwiftUI\n"
            "struct HelperShowcaseView: View {\n"
            "    var isActive: Bool = true\n"
            "    private var screenTitle: String { \"Dashboard\" }\n"
            "    private var statusCount: Int { 42 }\n"
            "    private var ratioVal: Double { 0.75 }\n"
            "    private var padVal: CGFloat { 12 }\n"
            "    private var isLocked: Bool { false }\n"
            "    private var accentTint: Color { .teal }\n"
            "    private var badgeLabel: String { isActive ? \"Online\" : \"Offline\" }\n"
            "    @ViewBuilder\n"
            "    private var headerBlock: some View {\n"
            "        VStack(alignment: .leading, spacing: 6) {\n"
            "            Text(screenTitle).font(.title2).foregroundStyle(accentTint)\n"
            "            Text(badgeLabel)\n"
            "            Text(\"Count: \\(statusCount) Ratio: \\(ratioVal)\")\n"
            "        }\n"
            "    }\n"
            "    private var footerChip: some View {\n"
            "        HStack(spacing: 4) {\n"
            "            Image(systemName: \"checkmark.seal.fill\")\n"
            "            Text(self.padVal)\n"
            "        }\n"
            "    }\n"
            "    private var outerSection: some View {\n"
            "        self.footerChip\n"
            "    }\n"
            "    var body: some View {\n"
            "        VStack(spacing: 12) {\n"
            "            headerBlock.padding(8)\n"
            "            outerSection\n"
            "            accentTint.frame(width: 24, height: 24)\n"
            "        }\n"
            "        .navigationTitle(screenTitle)\n"
            "        .tint(accentTint)\n"
            "        .interactiveDismissDisabled(isLocked)\n"
            "    }\n"
            "}\n";
        const char *req[] = {
            "_$s7SwiftUI4ViewPAAE26interactiveDismissDisabledyQrSbF",
            "_$s7SwiftUI4ViewPAAE26interactiveDismissDisabledyQrSbFQOMQ",
            "_$s7SwiftUI5ColorV4tealACvgZ",
        };
        expect_compile_and_syms("helpers_view_and_scalar", src, req, 3);
    }

    /* 2. Helper depth cap 8 allowed (chain of 7), depth > 8 rejected */
    {
        const char *src_ok =
            "import SwiftUI\n"
            "struct DeepOk: View {\n"
            "    private var h0: some View { Text(\"leaf\") }\n"
            "    private var h1: some View { h0 }\n"
            "    private var h2: some View { h1 }\n"
            "    private var h3: some View { h2 }\n"
            "    private var h4: some View { h3 }\n"
            "    private var h5: some View { h4 }\n"
            "    private var h6: some View { h5 }\n"
            "    var body: some View { h6 }\n"
            "}\n";
        expect_compile_and_syms("helper_depth_ok_7", src_ok, NULL, 0);

        const char *src_deep =
            "import SwiftUI\n"
            "struct DeepBad: View {\n"
            "    private var h0: some View { Text(\"leaf\") }\n"
            "    private var h1: some View { h0 }\n"
            "    private var h2: some View { h1 }\n"
            "    private var h3: some View { h2 }\n"
            "    private var h4: some View { h3 }\n"
            "    private var h5: some View { h4 }\n"
            "    private var h6: some View { h5 }\n"
            "    private var h7: some View { h6 }\n"
            "    private var h8: some View { h7 }\n"
            "    var body: some View { h8 }\n"
            "}\n";
        expect_reject("reject_helper_depth_cap", src_deep, "nesting depth exceeds");
    }

    /* 3. Helper rejections: recursion (direct & mutual), external private & non-private refs */
    expect_reject("reject_recursive_helper_direct",
        "import SwiftUI\n"
        "struct Rec1: View {\n"
        "    private var loop: some View { loop }\n"
        "    var body: some View { loop }\n"
        "}\n",
        "recursive helper view");

    expect_reject("reject_recursive_helper_mutual",
        "import SwiftUI\n"
        "struct Rec2: View {\n"
        "    private var a: some View { b }\n"
        "    private var b: some View { a }\n"
        "    var body: some View { a }\n"
        "}\n",
        "recursive helper view");

    expect_reject("reject_recursive_scalar_helper",
        "import SwiftUI\n"
        "struct RecScalar: View {\n"
        "    private var s1: String { s2 }\n"
        "    private var s2: String { s1 }\n"
        "    var body: some View { Text(s1) }\n"
        "}\n",
        "recursive helper property");

    expect_reject("reject_external_private_helper",
        "import SwiftUI\n"
        "struct HelperOwner: View {\n"
        "    private var sub: some View { Text(\"hi\") }\n"
        "    var body: some View { sub }\n"
        "}\n"
        "struct HelperCaller: View {\n"
        "    var body: some View { HelperOwner.sub }\n"
        "}\n",
        "cannot be referenced externally");

    expect_reject("reject_external_nonprivate_helper",
        "import SwiftUI\n"
        "struct HelperOwner2: View {\n"
        "    var pubSub: some View { Text(\"hi\") }\n"
        "    var body: some View { pubSub }\n"
        "}\n"
        "struct HelperCaller2: View {\n"
        "    var body: some View { HelperOwner2.pubSub }\n"
        "}\n",
        "non-private helper property");

    /* 4. Stored-property & @State default expressions */
    {
        const char *src =
            "import SwiftUI\n"
            "enum ViewMode {\n"
            "    case list\n"
            "    case grid\n"
            "}\n"
            "struct EntryItem: Identifiable {\n"
            "    let id: Int\n"
            "    let title: String\n"
            "    let active: Bool\n"
            "}\n"
            "struct DefaultsView: View {\n"
            "    var offset: CGFloat = .zero\n"
            "    var scale: Double = .zero\n"
            "    var point: CGPoint = .zero\n"
            "    var size: CGSize = .zero\n"
            "    var rect: CGRect = .zero\n"
            "    var bg: Color = .clear\n"
            "    var accent: Color = Color.indigo\n"
            "    var tags: [String] = []\n"
            "    var nums: [Int] = []\n"
            "    var lookup: [String: String] = [:]\n"
            "    var seen: Set<String> = []\n"
            "    var token: UUID = UUID()\n"
            "    var stamp: Date = Date()\n"
            "    var mode: ViewMode = .grid\n"
            "    var featured: EntryItem = EntryItem(id: 1, title: \"Home\", active: true)\n"
            "    @State private var sClear: Color = .clear\n"
            "    @State private var sColor: Color = Color.orange\n"
            "    @State private var sId: UUID = UUID()\n"
            "    @State private var sDate: Date = Date()\n"
            "    @State private var sTags: [String] = []\n"
            "    @State private var sDict: [String: Int] = [:]\n"
            "    @State private var sSet: Set<String> = []\n"
            "    @State private var sMode: ViewMode = ViewMode.list\n"
            "    @State private var sOptId: UUID? = UUID()\n"
            "    @State private var sOptDate: Date? = Date()\n"
            "    @State private var sItem: EntryItem = EntryItem(id: 2, title: \"Note\", active: false)\n"
            "    var body: some View {\n"
            "        VStack {\n"
            "            Text(\"Defaults\")\n"
            "        }\n"
            "    }\n"
            "}\n";
        const char *req[] = {
            "__swiftEmptyArrayStorage",
            "__swiftEmptyDictionarySingleton",
            "__swiftEmptySetSingleton",
            "_$s10Foundation4UUIDVACycfC",
            "_$s10Foundation4DateVACycfC",
            "_$s7SwiftUI5ColorV5clearACvgZ",
            "_$s7SwiftUI5ColorV6indigoACvgZ",
            "_$s7SwiftUI5ColorV6orangeACvgZ",
            "_$sSaMa",
            "_$sSDMa",
            "_$sShMa",
            "_$sSSSHsWP",
            /* Defaulted stored props must keep 0-arg init ABI */
            "_$s7W20DMod12DefaultsViewVACycfC",
        };
        expect_compile_and_syms("stored_and_state_defaults", src, req, 13);
    }

    /* 5. External 0-arg struct memberwise default */
    {
        const char *tkeys[] = { "ExtCfg" };
        const char *tvals[] = { "ExtLib" };
        SdTypeLayout layouts[] = {
            { "ExtCfg", "ExtLib", 'V', 8, 8, false, false },
        };
        SdOptions opts = default_opts();
        opts.type_module_keys[0] = tkeys[0];
        opts.type_module_vals[0] = tvals[0];
        opts.num_type_modules = 1;
        opts.extra_layouts = layouts;
        opts.num_extra_layouts = 1;
        const char *src =
            "import SwiftUI\n"
            "struct ExtDefaultView: View {\n"
            "    var cfg: ExtCfg = ExtCfg()\n"
            "    var body: some View { Text(\"Ext\") }\n"
            "}\n";
        const char *req[] = {
            "_$s6ExtLib0A3CfgVACycfC",
            "_$s7W20DMod14ExtDefaultViewVACycfC",
        };
        expect_compile_and_syms_ex("external_struct_default", src, &opts, req, 2, NULL, 0);
    }

    /* 6. All 4 new modifiers: presentationDetents, presentationDragIndicator, interactiveDismissDisabled, safeAreaInset */
    {
        const char *src =
            "import SwiftUI\n"
            "struct PresentationLayoutView: View {\n"
            "    @State private var showSheet: Bool = false\n"
            "    var canDismiss: Bool = true\n"
            "    var body: some View {\n"
            "        ScrollView {\n"
            "            Button(\"Open\") {\n"
            "                showSheet.toggle()\n"
            "            }\n"
            "        }\n"
            "        .safeAreaInset(edge: .bottom, alignment: .center, spacing: 8) {\n"
            "            Text(\"Bottom Bar\")\n"
            "        }\n"
            "        .safeAreaInset(edge: .top) {\n"
            "            Text(\"Top Bar\")\n"
            "        }\n"
            "        .safeAreaInset(edge: .leading, alignment: .top) {\n"
            "            Text(\"Rail\")\n"
            "        }\n"
            "        .sheet(isPresented: $showSheet) {\n"
            "            VStack {\n"
            "                Text(\"Sheet\")\n"
            "            }\n"
            "            .presentationDetents([.medium, .large, .height(280), .fraction(0.45)])\n"
            "            .presentationDragIndicator(.visible)\n"
            "            .interactiveDismissDisabled(!canDismiss)\n"
            "        }\n"
            "    }\n"
            "}\n";
        const char *req[] = {
            "_$s7SwiftUI18PresentationDetentVMa",
            "_$s7SwiftUI18PresentationDetentV6mediumACvgZ",
            "_$s7SwiftUI18PresentationDetentV5largeACvgZ",
            "_$s7SwiftUI18PresentationDetentV6heightyAC12CoreGraphics7CGFloatVFZ",
            "_$s7SwiftUI18PresentationDetentV8fractionyAC12CoreGraphics7CGFloatVFZ",
            "_$s7SwiftUI18PresentationDetentVSHAAMc",
            "_$sSh12arrayLiteralShyxGxd_tcfC",
            "_$s7SwiftUI4ViewPAAE19presentationDetentsyQrShyAA18PresentationDetentVGF",
            "_$s7SwiftUI4ViewPAAE19presentationDetentsyQrShyAA18PresentationDetentVGFQOMQ",
            "_$s7SwiftUI4ViewPAAE25presentationDragIndicatoryQrAA10VisibilityOF",
            "_$s7SwiftUI4ViewPAAE25presentationDragIndicatoryQrAA10VisibilityOFQOMQ",
            "_$s7SwiftUI4ViewPAAE26interactiveDismissDisabledyQrSbF",
            "_$s7SwiftUI4ViewPAAE26interactiveDismissDisabledyQrSbFQOMQ",
            "_$s7SwiftUI4ViewPAAE13safeAreaInset4edge9alignment7spacing7contentQrAA12VerticalEdgeO_AA19HorizontalAlignmentV12CoreGraphics7CGFloatVSgqd__yXEtAaBRd__lF",
            "_$s7SwiftUI4ViewPAAE13safeAreaInset4edge9alignment7spacing7contentQrAA12VerticalEdgeO_AA19HorizontalAlignmentV12CoreGraphics7CGFloatVSgqd__yXEtAaBRd__lFQOMQ",
            "_$s7SwiftUI4ViewPAAE13safeAreaInset4edge9alignment7spacing7contentQrAA14HorizontalEdgeO_AA17VerticalAlignmentV12CoreGraphics7CGFloatVSgqd__yXEtAaBRd__lF",
            "_$s7SwiftUI4ViewPAAE13safeAreaInset4edge9alignment7spacing7contentQrAA14HorizontalEdgeO_AA17VerticalAlignmentV12CoreGraphics7CGFloatVSgqd__yXEtAaBRd__lFQOMQ",
        };
        expect_compile_and_syms("presentation_and_safe_area_inset", src, req, 17);
    }

    /* 7. Modifier rejections */
    expect_reject("reject_bad_detent",
        "import SwiftUI\n"
        "struct BadDetent: View {\n"
        "    var body: some View { Text(\"x\").presentationDetents([.bogus]) }\n"
        "}\n",
        "unsupported PresentationDetent");

    expect_reject("reject_bad_drag_ind",
        "import SwiftUI\n"
        "struct BadDrag: View {\n"
        "    var body: some View { Text(\"x\").presentationDragIndicator(.never) }\n"
        "}\n",
        ".presentationDragIndicator expects");

    expect_reject("reject_bad_safe_area_edge",
        "import SwiftUI\n"
        "struct BadEdge: View {\n"
        "    var body: some View { Text(\"x\").safeAreaInset(edge: .all) { Text(\"b\") } }\n"
        "}\n",
        ".safeAreaInset expects edge");

    /* 8. Hard soundness invariants: DECL_INIT and non-empty DECL_EXTENSION rejected */
    expect_refused("reject_explicit_init",
        "import SwiftUI\n"
        "struct BadInit: View {\n"
        "    var x: Int\n"
        "    init(x: Int) { self.x = x }\n"
        "    var body: some View { Text(\"x\") }\n"
        "}\n");

    expect_refused("reject_nonempty_extension",
        "import SwiftUI\n"
        "struct ExtV: View {\n"
        "    var body: some View { Text(\"x\") }\n"
        "}\n"
        "extension ExtV {\n"
        "    var extra: Int { 1 }\n"
        "}\n");

    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
