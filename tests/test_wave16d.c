/*
 * test_wave16d.c — Verification suite for Wave-16D swiftui_dsl improvements.
 *
 * Tests:
 *   1. Exact byte-for-byte Swift 6.4.4 View memberwise init symbol parity vs Apple swiftc
 *      (30+ cases: repeated stdlib types, optionals, S<n><c> & A<n><idx> run-length,
 *      A<lower><UPPER> multi-sub compression, >26 substitutions A_ / A0_ / A2_...,
 *      word compression across module/view/labels/types, @Binding, @ObservedObject,
 *      @Bindable, custom structs/enums/classes, ObjC classes, closures, async closures,
 *      collections, and all 17 newly added built-in types).
 *   2. All 17 verified built-in types as View stored properties & Optionals (Mach-O symtab:
 *      0 empty "" symbols, 0 fabricated Observation.* symbols, 0 bogus 3__C symbols).
 *   3. Unknown cross-module type invariant preserved (dep_modules[0] = "Observation").
 *   4. SwiftUI Label, Button (dynamic String, coalesce, action:, invalid Int rejection),
 *      Text, NavigationStack, List, ForEach combined real-app view tests.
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
            if (require_list[ri] && require_list[ri][0] && strcmp(sname, require_list[ri]) == 0) {
                found[ri] = true;
            }
        }
    }
    for (size_t ri = 0; ri < nrequire && ri < 16; ri++) {
        if (require_list[ri] && require_list[ri][0] && !found[ri]) {
            /* Dump emitted tcfC symbols to help debugging */
            char got_buf[512] = {0};
            size_t gp = 0;
            for (uint32_t i = 0; i < st->nsyms; i++) {
                const char *sn = strs + syms[i].n_un.n_strx;
                if (strstr(sn, "tcfC")) {
                    int w = snprintf(got_buf + gp, sizeof(got_buf) - gp, "%s ", sn);
                    if (w > 0 && gp + (size_t)w < sizeof(got_buf)) gp += (size_t)w;
                }
            }
            snprintf(why, why_cap, "missing exact sym '%s' (got tcfC: %s)", require_list[ri], got_buf);
            free(buf);
            return false;
        }
    }
    free(buf);
    return true;
}

static bool scan_macho_substr(const char *obj_path,
                              const char *const *forbid_list, size_t nforbid,
                              const char *const *req_sub, size_t nreq,
                              char *why, size_t why_cap) {
    size_t len = 0;
    uint8_t *buf = slurp_file(obj_path, &len);
    if (!buf || len < sizeof(struct mach_header_64)) {
        free(buf);
        snprintf(why, why_cap, "cannot read Mach-O header");
        return false;
    }
    const struct mach_header_64 *hdr = (const struct mach_header_64 *)buf;
    const struct symtab_command *st = NULL;
    size_t off = sizeof(struct mach_header_64);
    for (uint32_t i = 0; i < hdr->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)(buf + off);
        if (lc->cmd == LC_SYMTAB) { st = (const struct symtab_command *)lc; break; }
        off += lc->cmdsize;
    }
    if (!st) { free(buf); snprintf(why, why_cap, "missing LC_SYMTAB"); return false; }
    bool found[16] = {0};
    const struct nlist_64 *syms = (const struct nlist_64 *)(buf + st->symoff);
    const char *strs = (const char *)(buf + st->stroff);
    for (uint32_t i = 0; i < st->nsyms; i++) {
        const char *sn = strs + syms[i].n_un.n_strx;
        if (sn[0] == '\0') {
            free(buf);
            snprintf(why, why_cap, "FOUND EMPTY \"\" SYMBOL at %u", i);
            return false;
        }
        for (size_t fi = 0; fi < nforbid; fi++) {
            if (forbid_list[fi] && strstr(sn, forbid_list[fi])) {
                snprintf(why, why_cap, "FOUND FORBIDDEN '%s'", sn);
                free(buf);
                return false;
            }
        }
        for (size_t ri = 0; ri < nreq && ri < 16; ri++) {
            if (req_sub[ri] && strstr(sn, req_sub[ri])) found[ri] = true;
        }
    }
    for (size_t ri = 0; ri < nreq && ri < 16; ri++) {
        if (req_sub[ri] && !found[ri]) {
            snprintf(why, why_cap, "missing required substr '%s'", req_sub[ri]);
            free(buf);
            return false;
        }
    }
    free(buf);
    return true;
}

static void expect_init_exact(const char *name, const SdOptions *opts,
                              const char *swift_src, const char *exact_sym) {
    const char *sp = "w16d_in.swift";
    const char *op = "w16d_out.o";
    unlink(op);
    write_tmp(sp, swift_src);
    char err[512] = {0};
    bool ok = sd_compile_file_to_obj(sp, op, opts, err, sizeof(err));
    if (!ok) {
        fprintf(stderr, "FAIL [%s]: compile failed: %s\n", name, err);
        g_fail++;
    } else {
        const char *forbid[] = { "Observation", "3__C" };
        const char *req[] = { exact_sym };
        char why[512] = {0};
        if (!scan_macho_symtab(op, forbid, 2, req, 1, why, sizeof(why))) {
            fprintf(stderr, "FAIL [%s]: %s\n", name, why);
            g_fail++;
        } else {
            printf("PASS [%s]: %s\n", name, exact_sym);
            g_pass++;
        }
    }
    unlink(sp);
    unlink(op);
}

static void expect_ok_sym_sub(const char *name, const SdOptions *opts,
                              const char *swift_src, const char *req1, const char *req2) {
    const char *sp = "w16d_in.swift";
    const char *op = "w16d_out.o";
    unlink(op);
    write_tmp(sp, swift_src);
    char err[512] = {0};
    bool ok = sd_compile_file_to_obj(sp, op, opts, err, sizeof(err));
    if (!ok) {
        fprintf(stderr, "FAIL [%s]: compile failed: %s\n", name, err);
        g_fail++;
    } else {
        const char *forbid[] = { "Observation", "3__C" };
        const char *req[2] = { req1, req2 };
        char why[512] = {0};
        if (!scan_macho_substr(op, forbid, 2, req, 2, why, sizeof(why))) {
            fprintf(stderr, "FAIL [%s]: %s\n", name, why);
            g_fail++;
        } else {
            printf("PASS [%s]: ok\n", name);
            g_pass++;
        }
    }
    unlink(sp);
    unlink(op);
}

static void expect_fail(const char *name, const SdOptions *opts,
                        const char *swift_src, const char *must_contain) {
    const char *sp = "w16d_in.swift";
    const char *op = "w16d_out.o";
    unlink(op);
    write_tmp(sp, swift_src);
    char err[512] = {0};
    bool ok = sd_compile_file_to_obj(sp, op, opts, err, sizeof(err));
    if (ok) {
        fprintf(stderr, "FAIL [%s]: expected failure, got success!\n", name);
        g_fail++;
    } else if (must_contain && !strstr(err, must_contain)) {
        fprintf(stderr, "FAIL [%s]: err '%s' missing '%s'\n", name, err, must_contain);
        g_fail++;
    } else {
        printf("PASS [%s]: cleanly rejected (%s)\n", name, err);
        g_pass++;
    }
    unlink(sp);
    unlink(op);
}

int main(void) {
    SdOptions base = {0};
    base.module_name = "ProbeM";
    base.dep_modules[0] = "Observation";
    base.num_dep_modules = 1;

    SdOptions edge = base;
    edge.module_name = "EdgeM";

    /* =====================================================================
     * 1. Exact byte-for-byte Swift 6.4.4 View init symbol parity (32 cases)
     *    Every expected symbol below was captured verbatim from Apple swiftc 6.4.4!
     * ===================================================================== */
    expect_init_exact("M01_str_str_optstr_optstr", &base,
        "import SwiftUI\nstruct M01: View { var a: String; var b: String; var c: String?; var d: String?; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M01V1a1b1c1dACSS_S2SSgAHtcfC");

    expect_init_exact("M02_str_x3", &base,
        "import SwiftUI\nstruct M02: View { var a: String; var b: String; var c: String; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M02V1a1b1cACSS_S2StcfC");

    expect_init_exact("M03_int_x4", &base,
        "import SwiftUI\nstruct M03: View { var a: Int; var b: Int; var c: Int; var d: Int; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M03V1a1b1c1dACSi_S3itcfC");

    expect_init_exact("M04_bool_bool_int_int", &base,
        "import SwiftUI\nstruct M04: View { var a: Bool; var b: Bool; var c: Int; var d: Int; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M04V1a1b1c1dACSb_SbS2itcfC");

    expect_init_exact("M05_alternating_str_int", &base,
        "import SwiftUI\nstruct M05: View { var a: String; var b: Int; var c: String; var d: Int; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M05V1a1b1c1dACSS_SiSSSitcfC");

    expect_init_exact("M06_opt_str_int_repeat", &base,
        "import SwiftUI\nstruct M06: View { var a: String?; var b: Int?; var c: String?; var d: Int?; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M06V1a1b1c1dACSSSg_SiSgAhItcfC");

    expect_init_exact("M07_cgfloat_repeat_and_opt", &base,
        "import SwiftUI\nstruct M07: View { var a: CGFloat; var b: CGFloat; var c: CGFloat?; var d: CGFloat?; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M07V1a1b1c1dAC12CoreGraphics7CGFloatV_A2JSgAKtcfC");

    expect_init_exact("M08_color_repeat_and_opt", &base,
        "import SwiftUI\nstruct M08: View { var a: Color; var b: Color; var c: Color?; var d: Color?; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M08V1a1b1c1dAC7SwiftUI5ColorV_A2JSgAKtcfC");

    expect_init_exact("M09_color_font_repeat", &base,
        "import SwiftUI\nstruct M09: View { var a: Color; var b: Font; var c: Color; var d: Font; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M09V1a1b1c1dAC7SwiftUI5ColorV_AH4FontVAjLtcfC");

    expect_init_exact("M10_closure_void_x2", &base,
        "import SwiftUI\nstruct M10: View { var a: () -> Void; var b: () -> Void; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M10V1a1bACyyc_yyctcfC");

    expect_init_exact("M11_closure_int_and_pair", &base,
        "import SwiftUI\nstruct M11: View { var a: (Int) -> Void; var b: (Int) -> Void; var c: (String, Int) -> Void; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M11V1a1b1cACySic_ySicySS_SitctcfC");

    expect_init_exact("M12_custom_struct_repeat_and_opt", &base,
        "import SwiftUI\nstruct CustomModel: Identifiable { let id: Int; let title: String }\n"
        "struct M12: View { var a: CustomModel; var b: CustomModel; var c: CustomModel?; var d: CustomModel?; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M12V1a1b1c1dAcA11CustomModelV_A2ISgAJtcfC");

    expect_init_exact("M13_arrays_custom_and_string", &base,
        "import SwiftUI\nstruct CustomModel: Identifiable { let id: Int; let title: String }\n"
        "struct M13: View { var a: [CustomModel]; var b: [CustomModel]; var c: [String]; var d: [String]; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M13V1a1b1c1dACSayAA11CustomModelVG_AJSaySSGAKtcfC");

    expect_init_exact("M14_bindings_repeat", &base,
        "import SwiftUI\nstruct M14: View { @Binding var a: String; @Binding var b: String; @Binding var c: Int; var d: String; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M14V1a1b1c1dAC7SwiftUI7BindingVySSG_AkJySiGSStcfC");

    expect_init_exact("M16_date_uuid_url_optdate", &base,
        "import SwiftUI\nstruct M16: View { var a: Date; var b: Date; var c: UUID; var d: URL; var e: Date?; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M16V1a1b1c1d1eAC10Foundation4DateV_AkI4UUIDVAI3URLVAKSgtcfC");

    expect_init_exact("M17_cg_geometry_objc", &base,
        "import SwiftUI\nstruct M17: View { var a: CGSize; var b: CGPoint; var c: CGRect; var d: CGSize; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M17V1a1b1c1dACSo6CGSizeV_So7CGPointVSo6CGRectVAItcfC");

    expect_init_exact("M18_dict_and_set", &base,
        "import SwiftUI\nstruct M18: View { var a: [String: Int]; var b: [String: Int]; var c: Set<String>; var d: Set<String>; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M18V1a1b1c1dACSDySSSiG_AHShySSGAItcfC");

    expect_init_exact("M19_local_enum_and_struct_word_sub", &base,
        "import SwiftUI\nenum CustomTone { case calm, alert }\nstruct CustomModel: Identifiable { let id: Int; let title: String }\n"
        "struct M19: View { var a: CustomTone; var b: CustomTone; var c: CustomModel; var d: CustomTone; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M19V1a1b1c1dAcA10CustomToneO_AiA0C5ModelVAItcfC");

    expect_init_exact("M20_uiimage_objc_and_opt", &base,
        "import SwiftUI\nstruct M20: View { var a: UIImage; var b: UIImage; var c: UIImage?; var d: UIImage?; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M20V1a1b1c1dACSo7UIImageC_A2ISgAJtcfC");

    expect_init_exact("M21_word_sub_labels_and_type", &base,
        "import SwiftUI\nstruct M21: View { var title: String; var subtitle: String; var titleColor: Color; var subtitleColor: Color; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M21V5title8subtitle0C5Color0dE0ACSS_SS7SwiftUI0E0VAJtcfC");

    expect_init_exact("M23_double_float_timeinterval", &base,
        "import SwiftUI\nstruct M23: View { var a: Double; var b: Double; var c: Float; var d: Float; var e: TimeInterval; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M23V1a1b1c1d1eACSd_SdS2fSdtcfC");

    expect_init_exact("M24_swiftui_layout_types", &base,
        "import SwiftUI\nstruct M24: View { var a: EdgeInsets; var b: UnitPoint; var c: Alignment; var d: HorizontalAlignment; var e: VerticalAlignment; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M24V1a1b1c1d1eAC7SwiftUI10EdgeInsetsV_AI9UnitPointVAI9AlignmentVAI010HorizontalI0VAI08VerticalI0VtcfC");

    expect_init_exact("M25_angle_axis_contentmode_lsk", &base,
        "import SwiftUI\nstruct M25: View { var a: Angle; var b: Axis; var c: ContentMode; var d: LocalizedStringKey; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M25V1a1b1c1dAC7SwiftUI5AngleV_AH4AxisOAH11ContentModeOAH18LocalizedStringKeyVtcfC");

    expect_init_exact("M26_cgvec_transform_uiedge_scalars", &base,
        "import SwiftUI\nstruct M26: View { var a: CGVector; var b: CGAffineTransform; var c: UIEdgeInsets; var d: UInt; var e: Int32; var f: UInt8; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M26V1a1b1c1d1e1fACSo8CGVectorV_So17CGAffineTransformVSo12UIEdgeInsetsVSus5Int32Vs5UInt8VtcfC");

    expect_init_exact("M27_edgeinsets_unitpoint_repeat", &base,
        "import SwiftUI\nstruct M27: View { var a: EdgeInsets; var b: EdgeInsets; var c: UnitPoint; var d: UnitPoint; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M27V1a1b1c1dAC7SwiftUI10EdgeInsetsV_AjH9UnitPointVALtcfC");

    expect_init_exact("M28_alignment_lsk_repeat", &base,
        "import SwiftUI\nstruct M28: View { var a: Alignment; var b: Alignment; var c: LocalizedStringKey; var d: LocalizedStringKey; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M28V1a1b1c1dAC7SwiftUI9AlignmentV_AjH18LocalizedStringKeyVALtcfC");

    expect_init_exact("M31_runs_str_int_optstr", &base,
        "import SwiftUI\nstruct M31: View { var a: String; var b: String; var c: String; var d: Int; var e: Int; var f: Int; var g: String?; var h: String?; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M31V1a1b1c1d1e1f1g1hACSS_S2SS3iSSSgALtcfC");

    expect_init_exact("M32_closure_string_and_pair", &base,
        "import SwiftUI\nstruct M32: View { var a: (String) -> Void; var b: (String) -> Void; var c: (String, String) -> Void; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M32V1a1b1cACySSc_ySScySS_SStctcfC");

    expect_init_exact("M34_binding_word_sub", &base,
        "import SwiftUI\nstruct M34: View { @Binding var text: String; @Binding var subtext: String; var showIcon: Bool; var iconColor: Color; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M34V4text7subtext8showIcon9iconColorAC7SwiftUI7BindingVySSG_AKSbAH0H0VtcfC");

    expect_init_exact("M35_opt_int_bool_multi_sub", &base,
        "import SwiftUI\nstruct M35: View { var a: Int?; var b: Int?; var c: Int?; var d: Bool?; var e: Bool?; var f: Int?; var body: some View { Text(\"x\") } }\n",
        "_$s6ProbeM3M35V1a1b1c1d1e1fACSiSg_A2JSbSgAkJtcfC");

    expect_init_exact("E01_over_26_substitutions", &edge,
        "import SwiftUI\nstruct E01: View {\n"
        "  var p0: String; var p1: Int; var p2: Color; var p3: Font; var p4: Date\n"
        "  var p5: UUID; var p6: URL; var p7: CGSize; var p8: CGPoint; var p9: CGRect\n"
        "  var p10: EdgeInsets; var p11: UnitPoint; var p12: Alignment; var p13: Angle; var p14: Axis\n"
        "  var p15: ContentMode; var p16: LocalizedStringKey; var p17: CGVector; var p18: CGAffineTransform; var p19: UIEdgeInsets\n"
        "  var p20: Color; var p21: Font; var p22: Date; var p23: EdgeInsets; var p24: CGVector; var p25: UIEdgeInsets\n"
        "  var body: some View { Text(\"x\") }\n}\n",
        "_$s5EdgeM3E01V2p02p12p22p32p42p52p62p72p82p93p103p113p123p133p143p153p163p173p183p193p203p213p223p233p243p25ACSS_Si7SwiftUI5ColorVA2_4FontV10Foundation4DateVA7_4UUIDVA7_3URLVSo6CGSizeVSo7CGPointVSo6CGRectVA2_0A6InsetsVA2_9UnitPointVA2_9AlignmentVA2_5AngleVA2_4AxisOA2_11ContentModeOA2_18LocalizedStringKeyVSo8CGVectorVSo17CGAffineTransformVSo12UIEdgeInsetsVA4_A6_A9_A21_A35_A39_tcfC");

    expect_init_exact("E05_dict_str_str_and_arr", &edge,
        "import SwiftUI\nstruct E05: View { var a: [String: String]; var b: [String: String]; var c: [String]; var d: [String]; var body: some View { Text(\"x\") } }\n",
        "_$s5EdgeM3E05V1a1b1c1dACSDyS2SG_AHSaySSGAItcfC");

    expect_init_exact("E11_bindable_unwrapped_init", &edge,
        "import SwiftUI\n@Observable final class ObsModel { var v: Int = 0 }\n"
        "struct E11: View { @Bindable var m1: ObsModel; @Bindable var m2: ObsModel; var body: some View { Text(\"x\") } }\n",
        "_$s5EdgeM3E11V2m12m2AcA8ObsModelC_AGtcfC");

    expect_init_exact("E15_multi_param_bool_closure", &edge,
        "import SwiftUI\nstruct E15: View { var a: (Int, String) -> Bool; var b: (Int, String) -> Bool; var body: some View { Text(\"x\") } }\n",
        "_$s5EdgeM3E15V1a1bACSbSi_SStc_SbSi_SStctcfC");

    expect_init_exact("E16_async_void_closure", &edge,
        "import SwiftUI\nstruct E16: View { var a: () async -> Void; var b: () async -> Void; var body: some View { Text(\"x\") } }\n",
        "_$s5EdgeM3E16V1a1bACyyYac_yyYactcfC");

    /* =====================================================================
     * 2. All 17 built-in types as Optionals + Verified fieldmd/N/Mn symbols
     * ===================================================================== */
    expect_ok_sym_sub("all_17_builtins_optionals", &base,
        "import SwiftUI\n"
        "struct OptHost: View {\n"
        "  var a: EdgeInsets?\n"
        "  var b: UnitPoint?\n"
        "  var c: Alignment?\n"
        "  var d: HorizontalAlignment?\n"
        "  var e: VerticalAlignment?\n"
        "  var f: Angle?\n"
        "  var g: Axis?\n"
        "  var h: ContentMode?\n"
        "  var i: LocalizedStringKey?\n"
        "  var j: CGVector?\n"
        "  var k: CGAffineTransform?\n"
        "  var l: UIEdgeInsets?\n"
        "  var m: TimeInterval?\n"
        "  var n: Float?\n"
        "  var o: UInt?\n"
        "  var p: Int32?\n"
        "  var q: UInt8?\n"
        "  var body: some View { Text(\"OK\") }\n"
        "}\n",
        "So8CGVectorVSg", "So12UIEdgeInsetsVSg");

    expect_ok_sym_sub("localized_string_key_vwt_sym", &base,
        "import SwiftUI\nstruct LSKHost: View { var k: LocalizedStringKey; var body: some View { Text(\"OK\") } }\n",
        "_$s7SwiftUI18LocalizedStringKeyVN", "_$s7SwiftUI18LocalizedStringKeyVMn");

    /* Invariant: unknown type still fails cleanly, NEVER fabricates Observation.* */
    expect_fail("unknown_type_never_fabricates_observation", &base,
        "import SwiftUI\nstruct Bad: View { var x: CompletelyUnknownType; var body: some View { Text(\"No\") } }\n",
        "unresolved module");

    /* =====================================================================
     * 3. SwiftUI Button / Label / Text / NavigationStack / List / ForEach
     * ===================================================================== */
    const char *k_btn_dyn = "_$s7SwiftUI6ButtonVA2A4TextVRszrlE_6actionACyAEGqd___yyctcSyRd__lufC";
    const char *k_lbl_dyn = "_$s7SwiftUI5LabelVA2A4TextVRszAA5ImageVRs_rlE_06systemE0ACyAeGGqd___SStcSyRd__lufC";

    expect_ok_sym_sub("button_dynamic_prop_title", &base,
        "import SwiftUI\nstruct BDyn: View {\n"
        "  var cta: String\n"
        "  @State var tapped: Bool = false\n"
        "  var body: some View { Button(cta) { tapped = true } }\n"
        "}\n",
        k_btn_dyn, NULL);

    expect_ok_sym_sub("button_coalesce_title", &base,
        "import SwiftUI\nstruct BCoal: View {\n"
        "  var optCta: String?\n"
        "  @State var tapped: Bool = false\n"
        "  var body: some View { Button(optCta ?? \"Continue\") { tapped = true } }\n"
        "}\n",
        k_btn_dyn, NULL);

    expect_ok_sym_sub("button_action_arg_trailing_label", &base,
        "import SwiftUI\nstruct BAct: View {\n"
        "  @State var tapped: Bool = false\n"
        "  var body: some View { Button(action: { tapped = true }) { Text(\"Go\") } }\n"
        "}\n",
        "_$s7SwiftUI6ButtonV6action5labelACyxGyyc_xyXEtcfC", NULL);

    expect_fail("button_invalid_int_title_rejected", &base,
        "import SwiftUI\nstruct BBad: View {\n"
        "  var count: Int = 1\n"
        "  var body: some View { Button(count) { } }\n"
        "}\n",
        "Button title");

    expect_ok_sym_sub("real_app_navstack_list_foreach_label_button", &base,
        "import SwiftUI\n"
        "struct RealScreen: View {\n"
        "  var items: [String]\n"
        "  var heading: String\n"
        "  var optAction: String?\n"
        "  @State var count: Int = 0\n"
        "  var body: some View {\n"
        "    NavigationStack {\n"
        "      List {\n"
        "        Label(heading, systemImage: \"airplane\")\n"
        "        ForEach(items, id: \\.self) { item in\n"
        "          Label(item, systemImage: \"star\")\n"
        "        }\n"
        "        Button(optAction ?? \"Add\") { count += 1 }\n"
        "        Text(\"Done\")\n"
        "      }\n"
        "    }\n"
        "  }\n"
        "}\n",
        k_lbl_dyn, k_btn_dyn);

    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
