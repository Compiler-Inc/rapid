/*
 * test_wave18d.c — Verification suite for Wave-18D swiftui_dsl improvements.
 *
 * Tests:
 *   1. Helper private static let literal constants & nested enums inside View structs
 *      (folding into padding, frame, cornerRadius, spacing, tracking, Text, Image,
 *      nav title; Swift ABI unaffected; clean rejection of non-literal constants,
 *      static var, nested enum methods/cases, and external cross-view references).
 *   2. Text/font styles: all 11 semantic fonts, standalone .monospacedDigit(),
 *      .strikethrough, .underline, .tracking (both on Text and generic View).
 *   3. Image modifiers: .resizable(), .scaledToFit(), .scaledToFill(),
 *      .aspectRatio(contentMode:), .aspectRatio(ratio, contentMode:),
 *      .renderingMode(.template/.original),
 *      .symbolRenderingMode(.monochrome/.hierarchical/.palette/.multicolor).
 *   4. Layout/scroll/nav modifiers: .scrollIndicators(.hidden/.visible),
 *      .navigationBarTitleDisplayMode(.inline/.large/.automatic),
 *      .navigationBarBackButtonHidden(_:),
 *      .buttonStyle(.plain/.bordered/.borderedProminent/.borderless).
 *   5. Containers & shapes: LazyVStack, LazyHStack, Section (plain, string title,
 *      header closure, header+footer), Ellipse() (standalone/fill/clipShape),
 *      RoundedRectangle(cornerRadius:style:), Capsule(style:).
 *   6. Hard symbol invariants: 0 empty "" symbols, 0 fabricated Observation.*
 *      symbols, 0 bogus 3__C symbols; explicit DECL_INIT and non-empty
 *      DECL_EXTENSION still cleanly rejected.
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
    *out_len = (size_t)sz;
    return buf;
}

static bool scan_macho_symtab(const char *obj_path,
                              const char *const *forbid_list, size_t nforbid,
                              const char *const *require_list, size_t nrequire,
                              char *why, size_t why_cap) {
    size_t len = 0;
    uint8_t *buf = slurp_file(obj_path, &len);
    if (!buf || len < sizeof(struct mach_header_64)) {
        free(buf);
        snprintf(why, why_cap, "cannot read Mach-O header");
        return false;
    }
    const struct mach_header_64 *hdr = (const struct mach_header_64 *)buf;
    if (hdr->magic != MH_MAGIC_64) {
        free(buf);
        snprintf(why, why_cap, "bad Mach-O magic 0x%x", hdr->magic);
        return false;
    }
    const struct symtab_command *st = NULL;
    size_t off = sizeof(struct mach_header_64);
    for (uint32_t i = 0; i < hdr->ncmds; i++) {
        if (off + sizeof(struct load_command) > len) break;
        const struct load_command *lc = (const struct load_command *)(buf + off);
        if (lc->cmd == LC_SYMTAB && lc->cmdsize >= sizeof(struct symtab_command)) {
            st = (const struct symtab_command *)lc;
            break;
        }
        if (lc->cmdsize == 0) break;
        off += lc->cmdsize;
    }
    if (!st) {
        free(buf);
        snprintf(why, why_cap, "missing LC_SYMTAB");
        return false;
    }
    if (st->stroff >= len || st->symoff + (size_t)st->nsyms * sizeof(struct nlist_64) > len) {
        free(buf);
        snprintf(why, why_cap, "corrupt LC_SYMTAB bounds");
        return false;
    }
    bool found[32] = {0};
    const struct nlist_64 *syms = (const struct nlist_64 *)(buf + st->symoff);
    const char *strs = (const char *)(buf + st->stroff);
    size_t str_max = len - st->stroff;
    for (uint32_t i = 0; i < st->nsyms; i++) {
        uint32_t so = syms[i].n_un.n_strx;
        if (so >= str_max) {
            free(buf);
            snprintf(why, why_cap, "symbol %u out-of-bounds strx %u", i, so);
            return false;
        }
        const char *sname = strs + so;
        if (sname[0] == '\0') {
            free(buf);
            snprintf(why, why_cap, "FOUND EMPTY \"\" SYMBOL at index %u", i);
            return false;
        }
        for (size_t fi = 0; fi < nforbid; fi++) {
            if (forbid_list[fi] && forbid_list[fi][0] && strstr(sname, forbid_list[fi])) {
                snprintf(why, why_cap, "FOUND FORBIDDEN SYMBOL '%s' (matched '%s')", sname, forbid_list[fi]);
                free(buf);
                return false;
            }
        }
        for (size_t ri = 0; ri < nrequire && ri < 32; ri++) {
            if (!found[ri] && strstr(sname, require_list[ri])) {
                found[ri] = true;
            }
        }
    }
    free(buf);
    for (size_t ri = 0; ri < nrequire && ri < 32; ri++) {
        if (!found[ri]) {
            snprintf(why, why_cap, "MISSING REQUIRED SYMBOL containing '%s'", require_list[ri]);
            return false;
        }
    }
    return true;
}

static bool compile_src(const char *tag, const char *swift_src, const char *out_obj,
                        char *err, size_t err_cap) {
    char in_path[256];
    snprintf(in_path, sizeof(in_path), "w18d_%s.swift", tag);
    write_tmp(in_path, swift_src);
    SdOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.minos_ver = sd_ver(26, 0, 0);
    opts.sdk_ver = sd_ver(27, 3, 0);
    opts.module_name = "W18DTest";
    opts.emit_views = true;
    opts.emit_app = true;
    bool ok = sd_compile_file_to_obj(in_path, out_obj, &opts, err, err_cap);
    unlink(in_path);
    return ok;
}

/* The lowering has learned to read these files, but not to translate all of them. They must not reach it. */
static void expect_refused(const char *name, const char *src) {
    char why[256];
    bool ok = swiftui_source_is_refused(src, why, sizeof(why)) && strncmp(why, "unproven", 8) == 0;
    printf("%s [%s]%s%s\n", ok ? "PASS" : "FAIL", name, ok ? " refused: " : ": not refused ", why);
    if (ok) g_pass++; else g_fail++;
}

static void expect_reject(const char *name, const char *src, const char *expect_substr) {
    char obj[256], err[512] = {0};
    snprintf(obj, sizeof(obj), "w18d_%s.o", name);
    bool ok = compile_src(name, src, obj, err, sizeof(err));
    unlink(obj);
    if (ok) {
        printf("FAIL [%s]: expected rejection, got success\n", name);
        g_fail++;
        return;
    }
    if (expect_substr && !strstr(err, expect_substr)) {
        printf("FAIL [%s]: rejected with '%s' (expected substr '%s')\n", name, err, expect_substr);
        g_fail++;
        return;
    }
    printf("PASS [%s] (rejected: %s)\n", name, err);
    g_pass++;
}

static const char *const k_hard_forbid[] = {
    "11Observation",
    "3__C",
};

static void expect_compile_and_syms(const char *name, const char *src,
                                    const char *const *req, size_t nreq) {
    char obj[256], err[512] = {0}, why[512] = {0};
    snprintf(obj, sizeof(obj), "w18d_%s.o", name);
    if (!compile_src(name, src, obj, err, sizeof(err))) {
        printf("FAIL [%s]: compile error: %s\n", name, err);
        g_fail++;
        unlink(obj);
        return;
    }
    if (!scan_macho_symtab(obj, k_hard_forbid, 2, req, nreq, why, sizeof(why))) {
        printf("FAIL [%s]: symtab check: %s\n", name, why);
        g_fail++;
        unlink(obj);
        return;
    }
    unlink(obj);
    printf("PASS [%s]\n", name);
    g_pass++;
}

int main(void) {
    /* 1. Helper private static let & nested enum folding */
    {
        const char *src =
            "import SwiftUI\n"
            "struct CardView: View {\n"
            "    private enum Layout {\n"
            "        static let pad: CGFloat = 12\n"
            "        static let corner: CGFloat = 16\n"
            "        static let gap: CGFloat = 8\n"
            "        static let tracking: CGFloat = 1.2\n"
            "    }\n"
            "    private static let iconSize: CGFloat = 24\n"
            "    private static let badgeTitle: String = \"Status\"\n"
            "    private static let hideBack: Bool = true\n"
            "    private static let maxRows: Int = 3\n"
            "    var title: String\n"
            "    var body: some View {\n"
            "        VStack(spacing: Layout.gap) {\n"
            "            Text(badgeTitle).tracking(Layout.tracking)\n"
            "            Text(title).padding(Layout.pad * 2)\n"
            "            Image(systemName: \"star.fill\")\n"
            "                .resizable()\n"
            "                .scaledToFit()\n"
            "                .frame(width: iconSize, height: Self.iconSize)\n"
            "            RoundedRectangle(cornerRadius: Layout.corner, style: .continuous)\n"
            "                .fill(Color.blue)\n"
            "                .frame(height: 12)\n"
            "            ForEach(0..<maxRows) { i in\n"
            "                Text(\"Item \\(i)\")\n"
            "            }\n"
            "        }\n"
            "        .padding(Layout.pad)\n"
            "        .navigationBarBackButtonHidden(hideBack)\n"
            "    }\n"
            "}\n";
        const char *req[] = {
            "_$s7SwiftUI4TextV8trackingyAC12CoreGraphics7CGFloatVF",
            "_$s7SwiftUI5ImageV9resizable9capInsets12resizingModeAcA04EdgeF0V_AC08ResizingH0OtF",
            "_$s7SwiftUI4ViewPAAE11scaledToFitQryF",
            "_$s7SwiftUI16RoundedRectangleV12cornerRadius5styleAC12CoreGraphics7CGFloatV_AA0C11CornerStyleOtcfC",
            "_$s7SwiftUI4ViewPAAE29navigationBarBackButtonHiddenyQrSbF",
        };
        expect_compile_and_syms("nested_enum_and_static_let", src, req, 5);
    }

    /* 2. Rejections: non-literal static let, static var, nested enum case/func, external refs */
    expect_reject("reject_non_literal_static_let",
        "import SwiftUI\n"
        "struct Bad1: View {\n"
        "    private static let size: CGFloat = foo()\n"
        "    var body: some View { Text(\"x\") }\n"
        "}\n",
        "non-literal");

    expect_reject("reject_nested_enum_non_literal",
        "import SwiftUI\n"
        "struct Bad2: View {\n"
        "    private enum Layout { static let pad: CGFloat = makePad() }\n"
        "    var body: some View { Text(\"x\") }\n"
        "}\n",
        "non-literal");

    expect_reject("reject_static_var",
        "import SwiftUI\n"
        "struct Bad3: View {\n"
        "    private static var x: Int = 1\n"
        "    var body: some View { Text(\"x\") }\n"
        "}\n",
        "static var");

    expect_refused("reject_nested_enum_with_case",
        "import SwiftUI\n"
        "struct Bad4: View {\n"
        "    private enum Mode { case a }\n"
        "    var body: some View { Text(\"x\") }\n"
        "}\n");

    expect_reject("reject_external_nested_enum_ref",
        "import SwiftUI\n"
        "struct Owner: View {\n"
        "    private enum Layout { static let pad: CGFloat = 10 }\n"
        "    var body: some View { Text(\"ok\").padding(Layout.pad) }\n"
        "}\n"
        "struct Other: View {\n"
        "    var body: some View { Text(\"bad\").padding(Owner.Layout.pad) }\n"
        "}\n",
        "cannot be referenced externally");

    expect_reject("reject_external_bare_enum_ref",
        "import SwiftUI\n"
        "struct Owner2: View {\n"
        "    private enum Metrics { static let gap: CGFloat = 6 }\n"
        "    var body: some View { VStack(spacing: Metrics.gap) { Text(\"a\") } }\n"
        "}\n"
        "struct Other2: View {\n"
        "    var body: some View { VStack(spacing: Metrics.gap) { Text(\"b\") } }\n"
        "}\n",
        "cannot be referenced");

    expect_reject("reject_external_static_let_ref",
        "import SwiftUI\n"
        "struct Owner3: View {\n"
        "    private static let k: CGFloat = 4\n"
        "    var body: some View { Text(\"a\").padding(k) }\n"
        "}\n"
        "struct Other3: View {\n"
        "    var body: some View { Text(\"b\").padding(Owner3.k) }\n"
        "}\n",
        "cannot be referenced externally");

    /* 3. Soundness invariants carried forward: DECL_INIT & non-empty DECL_EXTENSION */
    expect_refused("reject_explicit_init",
        "import SwiftUI\n"
        "struct BadInit: View {\n"
        "    var x: Int\n"
        "    init(x: Int) { self.x = x }\n"
        "    var body: some View { Text(\"x\") }\n"
        "}\n");

    expect_refused("reject_nonempty_extension",
        "import SwiftUI\n"
        "struct ExtV: View { var body: some View { Text(\"x\") } }\n"
        "extension ExtV { func helper() {} }\n");

    /* 4. All 11 semantic font styles */
    {
        const char *src =
            "import SwiftUI\n"
            "struct FontsView: View {\n"
            "    var body: some View {\n"
            "        VStack {\n"
            "            Text(\"1\").font(.largeTitle)\n"
            "            Text(\"2\").font(.title)\n"
            "            Text(\"3\").font(.title2)\n"
            "            Text(\"4\").font(.title3)\n"
            "            Text(\"5\").font(.headline)\n"
            "            Text(\"6\").font(.subheadline)\n"
            "            Text(\"7\").font(.body)\n"
            "            Text(\"8\").font(.callout)\n"
            "            Text(\"9\").font(.footnote)\n"
            "            Text(\"10\").font(.caption)\n"
            "            Text(\"11\").font(.caption2)\n"
            "        }\n"
            "    }\n"
            "}\n";
        const char *req[] = {
            "4FontV10largeTitleACvgZ",
            "4FontV5titleACvgZ",
            "4FontV6title2ACvgZ",
            "4FontV6title3ACvgZ",
            "4FontV8headlineACvgZ",
            "4FontV11subheadlineACvgZ",
            "4FontV4bodyACvgZ",
            "4FontV7calloutACvgZ",
            "4FontV8footnoteACvgZ",
            "4FontV7captionACvgZ",
            "4FontV8caption2ACvgZ",
        };
        expect_compile_and_syms("all_11_font_styles", src, req, 11);
    }

    /* 5. Text modifiers: monospacedDigit, strikethrough, underline, tracking (on Text & View) */
    {
        const char *src =
            "import SwiftUI\n"
            "struct TextModsView: View {\n"
            "    var body: some View {\n"
            "        VStack {\n"
            "            Text(\"12:34\").monospacedDigit()\n"
            "            Text(\"Old\").strikethrough(true, color: .red)\n"
            "            Text(\"Link\").underline(true, color: .blue)\n"
            "            Text(\"Wide\").tracking(2.5)\n"
            "            Text(\"Wrapped\").padding(4).monospacedDigit()\n"
            "            Text(\"Wrapped2\").padding(4).strikethrough(true, color: .gray)\n"
            "            Text(\"Wrapped3\").padding(4).underline(true)\n"
            "            Text(\"Wrapped4\").padding(4).tracking(1.0)\n"
            "        }\n"
            "    }\n"
            "}\n";
        const char *req[] = {
            "_$s7SwiftUI4TextV15monospacedDigitACyF",
            "_$s7SwiftUI4TextV13strikethrough_5colorACSb_AA5ColorVSgtF",
            "_$s7SwiftUI4TextV9underline_5colorACSb_AA5ColorVSgtF",
            "_$s7SwiftUI4TextV8trackingyAC12CoreGraphics7CGFloatVF",
            "_$s7SwiftUI4ViewPAAE15monospacedDigitQryF",
            "_$s7SwiftUI4ViewPAAE13strikethrough_7pattern5colorQrSb_AA4TextV9LineStyleV7PatternVAA5ColorVSgtF",
            "_$s7SwiftUI4ViewPAAE9underline_7pattern5colorQrSb_AA4TextV9LineStyleV7PatternVAA5ColorVSgtF",
            "_$s7SwiftUI4ViewPAAE8trackingyQr12CoreGraphics7CGFloatVF",
        };
        expect_compile_and_syms("text_and_view_text_mods", src, req, 8);
    }

    /* 6. Image modifiers: resizable, scaledToFit, scaledToFill, aspectRatio, renderingMode, symbolRenderingMode */
    {
        const char *src =
            "import SwiftUI\n"
            "struct ImgView: View {\n"
            "    var body: some View {\n"
            "        VStack {\n"
            "            Image(systemName: \"star\").resizable().renderingMode(.template).symbolRenderingMode(.monochrome).scaledToFit()\n"
            "            Image(systemName: \"heart\").resizable().renderingMode(.original).symbolRenderingMode(.hierarchical).scaledToFill()\n"
            "            Image(systemName: \"sun.max\").symbolRenderingMode(.palette).aspectRatio(contentMode: .fit)\n"
            "            Image(systemName: \"flame\").symbolRenderingMode(.multicolor).aspectRatio(1.5, contentMode: .fill)\n"
            "            Image(systemName: \"bolt\").padding(2).symbolRenderingMode(.hierarchical)\n"
            "        }\n"
            "    }\n"
            "}\n";
        const char *req[] = {
            "_$s7SwiftUI5ImageV9resizable9capInsets12resizingModeAcA04EdgeF0V_AC08ResizingH0OtF",
            "_$s7SwiftUI5ImageV13renderingModeyA2C017TemplateRenderingE0OSgF",
            "_$s7SwiftUI5ImageV19symbolRenderingModeyAcA06SymboleF0VSgF",
            "_$s7SwiftUI4ViewPAAE19symbolRenderingModeyQrAA06SymboleF0VSgF",
            "_$s7SwiftUI4ViewPAAE11scaledToFitQryF",
            "_$s7SwiftUI4ViewPAAE12scaledToFillQryF",
            "_$s7SwiftUI4ViewPAAE11aspectRatio_11contentModeQr12CoreGraphics7CGFloatVSg_AA07ContentG0OtF",
            "_$s7SwiftUI19SymbolRenderingModeV10monochromeACvgZ",
            "_$s7SwiftUI19SymbolRenderingModeV12hierarchicalACvgZ",
            "_$s7SwiftUI19SymbolRenderingModeV7paletteACvgZ",
            "_$s7SwiftUI19SymbolRenderingModeV10multicolorACvgZ",
        };
        expect_compile_and_syms("image_mods_all", src, req, 11);
    }

    /* 7. Scroll, nav, and buttonStyle modifiers */
    {
        const char *src =
            "import SwiftUI\n"
            "struct NavScrollBtnView: View {\n"
            "    var body: some View {\n"
            "        NavigationStack {\n"
            "            ScrollView {\n"
            "                VStack {\n"
            "                    Button(\"Plain\") {}.buttonStyle(.plain)\n"
            "                    Button(\"Bordered\") {}.buttonStyle(.bordered)\n"
            "                    Button(\"Prominent\") {}.buttonStyle(.borderedProminent)\n"
            "                    Button(\"Borderless\") {}.buttonStyle(.borderless)\n"
            "                }\n"
            "            }\n"
            "            .scrollIndicators(.hidden)\n"
            "            .navigationBarTitleDisplayMode(.inline)\n"
            "            .navigationBarBackButtonHidden(true)\n"
            "        }\n"
            "    }\n"
            "}\n"
            "struct NavScrollAltView: View {\n"
            "    var body: some View {\n"
            "        ScrollView { Text(\"x\") }\n"
            "            .scrollIndicators(.visible)\n"
            "            .navigationBarTitleDisplayMode(.large)\n"
            "            .navigationBarBackButtonHidden(false)\n"
            "    }\n"
            "}\n"
            "struct NavAutoView: View {\n"
            "    var body: some View {\n"
            "        Text(\"auto\").navigationBarTitleDisplayMode(.automatic)\n"
            "    }\n"
            "}\n";
        const char *req[] = {
            "_$s7SwiftUI4ViewPAAE16scrollIndicators_4axesQrAA25ScrollIndicatorVisibilityV_AA4AxisO3SetVtF",
            "_$s7SwiftUI4ViewPAAE29navigationBarTitleDisplayModeyQrAA010NavigationE4ItemV0fgH0OF",
            "_$s7SwiftUI4ViewPAAE29navigationBarBackButtonHiddenyQrSbF",
            "_$s7SwiftUI16PlainButtonStyleVMa",
            "_$s7SwiftUI19BorderedButtonStyleVMa",
            "_$s7SwiftUI28BorderedProminentButtonStyleVMa",
            "_$s7SwiftUI21BorderlessButtonStyleVMa",
            "_$s7SwiftUI25ScrollIndicatorVisibilityV6hiddenACvgZ",
            "_$s7SwiftUI25ScrollIndicatorVisibilityV7visibleACvgZ",
            "_$s7SwiftUI17NavigationBarItemV16TitleDisplayModeO6inlineyA2EmFWC",
            "_$s7SwiftUI17NavigationBarItemV16TitleDisplayModeO5largeyA2EmFWC",
            "_$s7SwiftUI17NavigationBarItemV16TitleDisplayModeO9automaticyA2EmFWC",
        };
        expect_compile_and_syms("scroll_nav_btn_styles", src, req, 12);
    }

    /* 8. Containers & shapes: LazyVStack, LazyHStack, Section variants, Ellipse, RoundedRectangle, Capsule */
    {
        const char *src =
            "import SwiftUI\n"
            "struct ContainersShapesView: View {\n"
            "    var body: some View {\n"
            "        ScrollView {\n"
            "            LazyVStack(alignment: .leading, spacing: 10) {\n"
            "                Section {\n"
            "                    Text(\"plain\")\n"
            "                }\n"
            "                Section(\"Titled\") {\n"
            "                    Text(\"titled\")\n"
            "                }\n"
            "                Section {\n"
            "                    Text(\"hf\")\n"
            "                } header: {\n"
            "                    Text(\"Hdr\")\n"
            "                } footer: {\n"
            "                    Text(\"Ftr\")\n"
            "                }\n"
            "                LazyHStack(alignment: .center, spacing: 6) {\n"
            "                    Ellipse().frame(width: 40, height: 24)\n"
            "                    Ellipse().fill(Color.teal).frame(width: 40, height: 24)\n"
            "                    Color.orange.frame(width: 40, height: 24).clipShape(Ellipse())\n"
            "                    RoundedRectangle(cornerRadius: 12, style: .continuous).frame(width: 40, height: 24)\n"
            "                    Capsule(style: .circular).frame(width: 50, height: 24)\n"
            "                }\n"
            "            }\n"
            "        }\n"
            "    }\n"
            "}\n";
        const char *req[] = {
            "_$s7SwiftUI10LazyVStackV9alignment7spacing11pinnedViews7contentACyxGAA19HorizontalAlignmentV_12CoreGraphics7CGFloatVSgAA016PinnedScrollableH0VxyXEtcfC",
            "_$s7SwiftUI10LazyHStackV9alignment7spacing11pinnedViews7contentACyxGAA17VerticalAlignmentV_12CoreGraphics7CGFloatVSgAA016PinnedScrollableH0VxyXEtcfC",
            "_$s7SwiftUI7SectionVA2A4ViewRzAaDR_AA05EmptyD0VRs0_rlE6header7contentACyxq_AFGx_q_yXEtcfC",
            "_$s7SwiftUI7SectionVA2A4ViewRzAaDR_AaDR0_rlE6header6footer7contentACyxq_q0_Gx_q0_q_yXEtcfC",
            "_$s7SwiftUI7EllipseVACycfC",
            "_$s7SwiftUI7EllipseVAA4ViewAAWP",
            "_$s7SwiftUI7EllipseVAA5ShapeAAWP",
            "_$s7SwiftUI16RoundedRectangleV12cornerRadius5styleAC12CoreGraphics7CGFloatV_AA0C11CornerStyleOtcfC",
            "_$s7SwiftUI7CapsuleV5styleAcA18RoundedCornerStyleO_tcfC",
        };
        expect_compile_and_syms("containers_and_shapes", src, req, 9);
    }

    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
