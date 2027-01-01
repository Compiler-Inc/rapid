/*
 * test_wave17d.c — Verification suite for Wave-17D swiftui_dsl improvements.
 *
 * Tests:
 *   1. Soundness rejections: explicit DECL_INIT in View structs, and
 *      DECL_EXTENSION with members (empty conformance extensions still allowed).
 *   2. 8 new verified @Environment keys (openURL, scenePhase,
 *      horizontalSizeClass, verticalSizeClass, displayScale, pixelLength,
 *      colorSchemeContrast, legibilityWeight).
 *   3. Views & shapes: EmptyView(), Rectangle(), Color.clear/primary/secondary/
 *      accentColor, Spacer(minLength:).
 *   4. Modifiers: .foregroundColor, .frame(maxWidth: .infinity) / flex frame,
 *      .padding(edges, len), .font(.system(size:weight:design:)),
 *      .background/.overlay trailing closures, .clipped, .id, .allowsHitTesting,
 *      .zIndex, .scaleEffect, .offset, .rotationEffect.
 *   5. Access control (private/internal/public) and defaulted @State / stored
 *      properties.
 *   6. Hard symbol invariants: 0 empty "" symbols, 0 fabricated Observation.*
 *      symbols, 0 bogus 3__C symbols.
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
    bool found[16] = {0};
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
        for (size_t ri = 0; ri < nrequire && ri < 16; ri++) {
            if (require_list[ri] && require_list[ri][0] && strstr(sname, require_list[ri])) {
                found[ri] = true;
            }
        }
    }
    free(buf);
    for (size_t ri = 0; ri < nrequire && ri < 16; ri++) {
        if (require_list[ri] && require_list[ri][0] && !found[ri]) {
            snprintf(why, why_cap, "missing required symbol substring '%s'", require_list[ri]);
            return false;
        }
    }
    return true;
}

static bool scan_exact_sym(const char *obj_path, const char *exact_sym) {
    size_t len = 0;
    uint8_t *buf = slurp_file(obj_path, &len);
    if (!buf || len < sizeof(struct mach_header_64)) { free(buf); return false; }
    const struct mach_header_64 *hdr = (const struct mach_header_64 *)buf;
    const struct symtab_command *st = NULL;
    size_t off = sizeof(struct mach_header_64);
    for (uint32_t i = 0; i < hdr->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)(buf + off);
        if (lc->cmd == LC_SYMTAB) { st = (const struct symtab_command *)lc; break; }
        if (lc->cmdsize == 0) break;
        off += lc->cmdsize;
    }
    if (!st) { free(buf); return false; }
    const struct nlist_64 *syms = (const struct nlist_64 *)(buf + st->symoff);
    const char *strs = (const char *)(buf + st->stroff);
    bool ok = false;
    for (uint32_t i = 0; i < st->nsyms; i++) {
        if (strcmp(strs + syms[i].n_un.n_strx, exact_sym) == 0) { ok = true; break; }
    }
    free(buf);
    return ok;
}

static const char *const k_forbid[] = { "11Observation", "3__C" };

static void expect_ok(const char *name, const SdOptions *opts, const char *src,
                      const char *const *reqs, size_t nreqs) {
    char sw[128], ob[128], err[512] = {0}, why[512] = {0};
    snprintf(sw, sizeof(sw), "w17d_%s.swift", name);
    snprintf(ob, sizeof(ob), "w17d_%s.o", name);
    write_tmp(sw, src);
    bool ok = sd_compile_file_to_obj(sw, ob, opts, err, sizeof(err));
    if (!ok) {
        printf("FAIL [%s]: compile failed: %s\n", name, err);
        g_fail++;
    } else if (!scan_macho_symtab(ob, k_forbid, 2, reqs, nreqs, why, sizeof(why))) {
        printf("FAIL [%s]: symtab check failed: %s\n", name, why);
        g_fail++;
    } else {
        printf("PASS [%s]\n", name);
        g_pass++;
    }
    unlink(sw);
    unlink(ob);
}

/* The lowering has learned to read these files, but not to translate all of them. They must not reach it. */
static void expect_refused(const char *name, const char *src) {
    char why[256];
    bool ok = swiftui_source_is_refused(src, why, sizeof(why)) && strncmp(why, "unproven", 8) == 0;
    printf("%s [%s]%s%s\n", ok ? "PASS" : "FAIL", name, ok ? " refused: " : ": not refused ", why);
    if (ok) g_pass++; else g_fail++;
}

static void expect_fail(const char *name, const SdOptions *opts, const char *src, const char *expect_sub) {
    char sw[128], ob[128], err[512] = {0};
    snprintf(sw, sizeof(sw), "w17d_%s.swift", name);
    snprintf(ob, sizeof(ob), "w17d_%s.o", name);
    write_tmp(sw, src);
    bool ok = sd_compile_file_to_obj(sw, ob, opts, err, sizeof(err));
    if (ok) {
        printf("FAIL [%s]: expected failure matching '%s', but succeeded!\n", name, expect_sub);
        g_fail++;
    } else if (expect_sub && !strstr(err, expect_sub)) {
        printf("FAIL [%s]: error '%s' missing '%s'\n", name, err, expect_sub);
        g_fail++;
    } else {
        printf("PASS [%s] (rejected: %s)\n", name, err);
        g_pass++;
    }
    unlink(sw);
    unlink(ob);
}

static void expect_init_exact(const char *name, const SdOptions *opts, const char *src, const char *exact_init) {
    char sw[128], ob[128], err[512] = {0}, why[512] = {0};
    snprintf(sw, sizeof(sw), "w17d_%s.swift", name);
    snprintf(ob, sizeof(ob), "w17d_%s.o", name);
    write_tmp(sw, src);
    bool ok = sd_compile_file_to_obj(sw, ob, opts, err, sizeof(err));
    if (!ok) {
        printf("FAIL [%s]: compile failed: %s\n", name, err);
        g_fail++;
    } else if (!scan_macho_symtab(ob, k_forbid, 2, NULL, 0, why, sizeof(why))) {
        printf("FAIL [%s]: symtab invariant failed: %s\n", name, why);
        g_fail++;
    } else if (!scan_exact_sym(ob, exact_init)) {
        printf("FAIL [%s]: missing exact init symbol '%s'\n", name, exact_init);
        g_fail++;
    } else {
        printf("PASS [%s]\n", name);
        g_pass++;
    }
    unlink(sw);
    unlink(ob);
}

int main(void) {
    SdOptions base = {0};
    base.minos_ver = sd_ver(26, 0, 0);
    base.sdk_ver = sd_ver(27, 3, 0);
    base.module_name = "W17D";
    base.dep_modules[0] = "Observation";
    base.num_dep_modules = 1;
    base.emit_views = true;
    base.emit_app = true;

    /* =====================================================================
     * 1. Soundness rejections: explicit DECL_INIT & DECL_EXTENSION w/ members
     * ===================================================================== */
    expect_refused("reject_explicit_init_params",
        "import SwiftUI\n"
        "struct BadInit: View {\n"
        "  var x: Int\n"
        "  init(x: Int) { self.x = x }\n"
        "  var body: some View { Text(\"no\") }\n"
        "}\n");

    expect_refused("reject_explicit_init_empty",
        "import SwiftUI\n"
        "struct BadInit2: View {\n"
        "  @State var count: Int = 0\n"
        "  init() { }\n"
        "  var body: some View { Text(\"no\") }\n"
        "}\n");

    expect_refused("reject_extension_with_func",
        "import SwiftUI\n"
        "struct Good: View { var body: some View { Text(\"ok\") } }\n"
        "extension Good { func helper() -> Int { 1 } }\n");

    expect_refused("reject_extension_with_var",
        "import SwiftUI\n"
        "struct Good2: View { var body: some View { Text(\"ok\") } }\n"
        "extension Good2 { var extra: String { \"x\" } }\n");

    expect_ok("allow_empty_extension", &base,
        "import SwiftUI\n"
        "struct EmptyExtV: View { var body: some View { Text(\"ok\") } }\n"
        "extension EmptyExtV: Sendable { }\n",
        NULL, 0);

    /* =====================================================================
     * 2. All 8 new @Environment keys
     * ===================================================================== */
    {
        const char *reqs[] = {
            "_$s7SwiftUI17EnvironmentValuesV7openURLAA13OpenURLActionVvg",
            "_$s7SwiftUI13OpenURLActionVMn",
        };
        expect_ok("env_openURL", &base,
            "import SwiftUI\n"
            "struct EOpen: View {\n"
            "  @Environment(\\.openURL) private var openURL\n"
            "  var body: some View { Text(\"url\") }\n"
            "}\n", reqs, 2);
    }
    {
        const char *reqs[] = {
            "_$s7SwiftUI17EnvironmentValuesV10scenePhaseAA05SceneF0Ovg",
            "_$s7SwiftUI10ScenePhaseOMn",
        };
        expect_ok("env_scenePhase", &base,
            "import SwiftUI\n"
            "struct EPhase: View {\n"
            "  @Environment(\\.scenePhase) var scenePhase\n"
            "  var body: some View { Text(\"phase\") }\n"
            "}\n", reqs, 2);
    }
    {
        const char *reqs[] = {
            "_$s7SwiftUI17EnvironmentValuesV19horizontalSizeClassAA013UserInterfacefG0OSgvg",
            "_$s7SwiftUI22UserInterfaceSizeClassOMn",
        };
        expect_ok("env_horizontalSizeClass", &base,
            "import SwiftUI\n"
            "struct EHSize: View {\n"
            "  @Environment(\\.horizontalSizeClass) var hSize\n"
            "  var body: some View { Text(\"h\") }\n"
            "}\n", reqs, 2);
    }
    {
        const char *reqs[] = {
            "_$s7SwiftUI17EnvironmentValuesV17verticalSizeClassAA013UserInterfacefG0OSgvg",
            "_$s7SwiftUI22UserInterfaceSizeClassOMn",
        };
        expect_ok("env_verticalSizeClass", &base,
            "import SwiftUI\n"
            "struct EVSize: View {\n"
            "  @Environment(\\.verticalSizeClass) var vSize\n"
            "  var body: some View { Text(\"v\") }\n"
            "}\n", reqs, 2);
    }
    {
        const char *reqs[] = {
            "_$s7SwiftUI17EnvironmentValuesV12displayScale12CoreGraphics7CGFloatVvg",
            "_$s12CoreGraphics7CGFloatVMn",
        };
        expect_ok("env_displayScale", &base,
            "import SwiftUI\n"
            "struct EDScale: View {\n"
            "  @Environment(\\.displayScale) var scale\n"
            "  var body: some View { Text(\"ds\") }\n"
            "}\n", reqs, 2);
    }
    {
        const char *reqs[] = {
            "_$s7SwiftUI17EnvironmentValuesV11pixelLength12CoreGraphics7CGFloatVvg",
            "_$s12CoreGraphics7CGFloatVMn",
        };
        expect_ok("env_pixelLength", &base,
            "import SwiftUI\n"
            "struct EPx: View {\n"
            "  @Environment(\\.pixelLength) var px\n"
            "  var body: some View { Text(\"px\") }\n"
            "}\n", reqs, 2);
    }
    {
        const char *reqs[] = {
            "_$s7SwiftUI17EnvironmentValuesV19colorSchemeContrastAA05ColorfG0Ovg",
            "_$s7SwiftUI19ColorSchemeContrastOMn",
        };
        expect_ok("env_colorSchemeContrast", &base,
            "import SwiftUI\n"
            "struct ECSContrast: View {\n"
            "  @Environment(\\.colorSchemeContrast) var contrast\n"
            "  var body: some View { Text(\"c\") }\n"
            "}\n", reqs, 2);
    }
    {
        const char *reqs[] = {
            "_$s7SwiftUI17EnvironmentValuesV16legibilityWeightAA010LegibilityF0OSgvg",
            "_$s7SwiftUI16LegibilityWeightOMn",
        };
        expect_ok("env_legibilityWeight", &base,
            "import SwiftUI\n"
            "struct ELegib: View {\n"
            "  @Environment(\\.legibilityWeight) var lw\n"
            "  var body: some View { Text(\"l\") }\n"
            "}\n", reqs, 2);
    }
    {
        const char *reqs[] = {
            "_$s7SwiftUI17EnvironmentValuesV7openURLAA13OpenURLActionVvg",
            "_$s7SwiftUI17EnvironmentValuesV10scenePhaseAA05SceneF0Ovg",
            "_$s7SwiftUI17EnvironmentValuesV19horizontalSizeClassAA013UserInterfacefG0OSgvg",
            "_$s7SwiftUI17EnvironmentValuesV17verticalSizeClassAA013UserInterfacefG0OSgvg",
            "_$s7SwiftUI17EnvironmentValuesV12displayScale12CoreGraphics7CGFloatVvg",
            "_$s7SwiftUI17EnvironmentValuesV11pixelLength12CoreGraphics7CGFloatVvg",
            "_$s7SwiftUI17EnvironmentValuesV19colorSchemeContrastAA05ColorfG0Ovg",
            "_$s7SwiftUI17EnvironmentValuesV16legibilityWeightAA010LegibilityF0OSgvg",
        };
        expect_ok("env_all_8_combined", &base,
            "import SwiftUI\n"
            "struct AllEnv: View {\n"
            "  @Environment(\\.openURL) private var openURL\n"
            "  @Environment(\\.scenePhase) private var scenePhase\n"
            "  @Environment(\\.horizontalSizeClass) private var hSize\n"
            "  @Environment(\\.verticalSizeClass) private var vSize\n"
            "  @Environment(\\.displayScale) private var displayScale\n"
            "  @Environment(\\.pixelLength) private var pixelLength\n"
            "  @Environment(\\.colorSchemeContrast) private var contrast\n"
            "  @Environment(\\.legibilityWeight) private var legib\n"
            "  var body: some View { Text(\"all\") }\n"
            "}\n", reqs, 8);
    }

    /* =====================================================================
     * 3. Views & Shapes: EmptyView, Rectangle, Color.*, Spacer(minLength:)
     * ===================================================================== */
    {
        const char *reqs[] = {
            "_$s7SwiftUI9EmptyViewVAA0D0AAMc",
            "_$s7SwiftUI9RectangleVAA4ViewAAMc",
            "_$s7SwiftUI5ColorV5clearACvgZ",
            "_$s7SwiftUI5ColorV7primaryACvgZ",
            "_$s7SwiftUI5ColorV9secondaryACvgZ",
            "_$s7SwiftUI5ColorV06accentC0ACvgZ",
            "_$s7SwiftUI6SpacerV9minLengthAC12CoreGraphics7CGFloatVSg_tcfC",
        };
        expect_ok("views_shapes_colors_spacer", &base,
            "import SwiftUI\n"
            "struct ShapesV: View {\n"
            "  var body: some View {\n"
            "    VStack {\n"
            "      EmptyView()\n"
            "      Rectangle().frame(height: 12)\n"
            "      Color.clear.frame(height: 4)\n"
            "      Color.primary.frame(height: 4)\n"
            "      Color.secondary.frame(height: 4)\n"
            "      Color.accentColor.frame(height: 4)\n"
            "      Spacer(minLength: 16)\n"
            "    }\n"
            "  }\n"
            "}\n", reqs, 7);
    }
    {
        const char *reqs[] = {
            "_$s7SwiftUI9RectangleVAA5ShapeAAWP",
            "_$s7SwiftUI11_ClipEffectVMn",
        };
        expect_ok("rectangle_fill_and_clipshape", &base,
            "import SwiftUI\n"
            "struct RectOps: View {\n"
            "  var body: some View {\n"
            "    VStack {\n"
            "      Rectangle().fill(.accentColor)\n"
            "      Text(\"clipped\").clipShape(Rectangle())\n"
            "    }\n"
            "  }\n"
            "}\n", reqs, 2);
    }

    /* =====================================================================
     * 4. Modifiers: fgColor, flex frame, padding edges, font.system,
     *    background/overlay closures, clipped, id, allowsHitTesting,
     *    zIndex, scaleEffect, offset, rotationEffect
     * ===================================================================== */
    {
        const char *reqs[] = {
            "_$s7SwiftUI4TextV15foregroundColoryAcA0E0VSgF",
            "_$s7SwiftUI4ViewPAAE15foregroundColoryQrAA0E0VSgF",
            "_$s7SwiftUI5ColorV06accentC0ACvgZ",
            "_$s7SwiftUI5ColorV9secondaryACvgZ",
        };
        expect_ok("mod_foregroundColor", &base,
            "import SwiftUI\n"
            "struct FgV: View {\n"
            "  var body: some View {\n"
            "    VStack {\n"
            "      Text(\"accent\").foregroundColor(.accentColor)\n"
            "      Text(\"sec\").foregroundColor(.secondary)\n"
            "      Text(\"nil\").foregroundColor(nil)\n"
            "      Rectangle().foregroundColor(.primary)\n"
            "    }\n"
            "  }\n"
            "}\n", reqs, 4);
    }
    {
        const char *reqs[] = {
            "_$s7SwiftUI4ViewPAAE5frame8minWidth05idealF003maxF00E6Height0gI00hI09alignmentQr12CoreGraphics7CGFloatVSg_A5oA9AlignmentVtF",
            "_$s7SwiftUI4EdgeO3SetV10horizontalAEvgZ",
            "_$s7SwiftUI4EdgeO3SetV8verticalAEvgZ",
            "_$s7SwiftUI4EdgeO3SetV3topAEvgZ",
            "_$s7SwiftUI4EdgeO3SetV6bottomAEvgZ",
            "_$s7SwiftUI4EdgeO3SetV7leadingAEvgZ",
            "_$s7SwiftUI4EdgeO3SetV8trailingAEvgZ",
        };
        expect_ok("mod_flex_frame_and_padding_edges", &base,
            "import SwiftUI\n"
            "struct LayoutV: View {\n"
            "  var body: some View {\n"
            "    VStack {\n"
            "      Text(\"full\").frame(maxWidth: .infinity).padding(.horizontal, 16)\n"
            "      Text(\"flex\").frame(minWidth: 20, maxWidth: .infinity, minHeight: 10, maxHeight: 80, alignment: .leading).padding(.vertical, 8)\n"
            "      Text(\"t\").padding(.top, 4).padding(.bottom, 4).padding(.leading, 8).padding(.trailing, 8)\n"
            "    }\n"
            "  }\n"
            "}\n", reqs, 7);
    }
    {
        const char *reqs[] = {
            "_$s7SwiftUI4FontV6system4size6weight6designAC12CoreGraphics7CGFloatV_AC6WeightVSgAC6DesignOSgtFZ",
            "_$s7SwiftUI4FontV6DesignO7roundedyA2EmFWC",
            "_$s7SwiftUI4FontV6DesignO10monospacedyA2EmFWC",
            "_$s7SwiftUI4FontV6DesignO5serifyA2EmFWC",
            "_$s7SwiftUI4FontV6WeightV8semiboldAEvgZ",
            "_$s7SwiftUI4FontV6WeightV10ultraLightAEvgZ",
        };
        expect_ok("mod_font_system", &base,
            "import SwiftUI\n"
            "struct FontV: View {\n"
            "  var body: some View {\n"
            "    VStack {\n"
            "      Text(\"rounded\").font(.system(size: 20, weight: .semibold, design: .rounded))\n"
            "      Text(\"mono\").font(.system(size: 14, weight: .ultraLight, design: .monospaced))\n"
            "      VStack { Text(\"serif\") }.font(.system(size: 16, weight: .bold, design: .serif))\n"
            "      Text(\"plain\").font(.system(size: 12))\n"
            "    }\n"
            "  }\n"
            "}\n", reqs, 6);
    }
    {
        const char *reqs[] = {
            "_$s7SwiftUI4ViewPAAE10background9alignment7contentQrAA9AlignmentV_qd__yXEtAaBRd__lF",
            "_$s7SwiftUI4ViewPAAE7overlay9alignment7contentQrAA9AlignmentV_qd__yXEtAaBRd__lF",
            "_$s7SwiftUI5ColorV9secondaryACvgZ",
        };
        expect_ok("mod_bg_overlay_closures", &base,
            "import SwiftUI\n"
            "struct BgOvV: View {\n"
            "  var body: some View {\n"
            "    Text(\"Card\")\n"
            "      .padding(12)\n"
            "      .background { Color.secondary }\n"
            "      .overlay(alignment: .topTrailing) { EmptyView() }\n"
            "      .overlay(content: { Rectangle().frame(height: 1) })\n"
            "  }\n"
            "}\n", reqs, 3);
    }
    {
        const char *reqs[] = {
            "_$s7SwiftUI4ViewPAAE7clipped11antialiasedQrSb_tF",
            "_$s7SwiftUI4ViewPAAE2idyQrqd__SHRd__lF",
            "_$s7SwiftUI4ViewPAAE16allowsHitTestingyQrSbF",
            "_$s7SwiftUI4ViewPAAE6zIndexyQrSdF",
            "_$s7SwiftUI4ViewPAAE11scaleEffect_6anchorQr12CoreGraphics7CGFloatV_AA9UnitPointVtF",
            "_$s7SwiftUI4ViewPAAE11scaleEffect1x1y6anchorQr12CoreGraphics7CGFloatV_AjA9UnitPointVtF",
            "_$s7SwiftUI4ViewPAAE6offset1x1yQr12CoreGraphics7CGFloatV_AItF",
            "_$s7SwiftUI4ViewPAAE14rotationEffect_6anchorQrAA5AngleV_AA9UnitPointVtF",
        };
        expect_ok("mod_effects_id_zindex_hit_clip", &base,
            "import SwiftUI\n"
            "struct EffV: View {\n"
            "  var rowId: String\n"
            "  var locked: Bool\n"
            "  var layer: Double\n"
            "  var body: some View {\n"
            "    VStack {\n"
            "      Text(\"a\").clipped().id(\"hero\").allowsHitTesting(false).zIndex(2.5)\n"
            "      Text(\"b\").clipped(antialiased: false).id(42).allowsHitTesting(!locked).zIndex(layer)\n"
            "      Text(\"c\").id(rowId).scaleEffect(1.2).offset(x: 8, y: -4).rotationEffect(.degrees(15))\n"
            "      Text(\"d\").scaleEffect(x: 1.1, y: 0.9, anchor: .topLeading).rotationEffect(.radians(0.25), anchor: .bottomTrailing)\n"
            "      Text(\"e\").rotationEffect(Angle(degrees: -10))\n"
            "    }\n"
            "  }\n"
            "}\n", reqs, 8);
    }

    /* =====================================================================
     * 5. Access control & defaulted @State / stored properties
     * ===================================================================== */
    expect_init_exact("access_control_and_defaults", &base,
        "import SwiftUI\n"
        "struct AccessV: View {\n"
        "  public var title: String\n"
        "  internal var subtitle: String = \"Sub\"\n"
        "  private var badge: Int = 1\n"
        "  @State private var toggled: Bool = false\n"
        "  @State var counter: Int = 0\n"
        "  var body: some View { Text(title) }\n"
        "}\n",
        "_$s4W17D7AccessVV5titleACSS_tcfC");

    /* Unknown cross-module type invariant preserved */
    expect_fail("unknown_type_never_fabricates_observation", &base,
        "import SwiftUI\n"
        "struct BadU: View { var x: TotallyFakeType; var body: some View { Text(\"no\") } }\n",
        "unresolved module");

    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
