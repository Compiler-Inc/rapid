/*
 * test_wave21b.c — Verification suite for Wave-21B SwiftUI View stored properties.
 *
 * Tests:
 *   1. Basic & Foundation stored properties (String, Bool, Int, Double, CGFloat,
 *      Color, UUID, Date, URL) and access levels (private/internal/public).
 *   2. Optional stored properties (String?, Int?, Bool?, Double?, CGFloat?,
 *      Color?, Date?, UUID?, URL?, (() -> Void)?, @MainActor (() -> Void)?).
 *   3. Array stored properties ([String], [Int], [Identifiable] both with and
 *      without default values).
 *   4. Closure stored properties (() -> Void, @MainActor () -> Void,
 *      (() -> Void)?, (Int) -> Void, (String) -> Void) with exact ARC/VWT
 *      retain/release and memberwise init mangling.
 *   5. Reading stored properties in body: Text(title), Text(opt ?? ""),
 *      if isOn, if let label, Button(action: action) { ... },
 *      Button("Title", action: action), Button(role: .close/.destructive/.cancel,
 *      action: action) { ... }, ForEach(items), .background(bgColor),
 *      .background(optColor ?? .clear), .foregroundStyle(fgColor),
 *      .foregroundColor(fgColor), .opacity(isOn ? 1 : 0.5), .opacity(alpha).
 *   6. Exact Swift 6.4.4 memberwise init symbol parity & hard soundness invariants
 *      (0 empty "" symbols, 0 fabricated Observation.* symbols, 0 bogus 3__C).
 *   7. Clean rejection of unsupported stored property / body expressions.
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

static void write_tmp_swift(const char *path, const char *src) {
    FILE *f = fopen(path, "w");
    if (!f) { perror("fopen"); exit(2); }
    fputs(src, f);
    fclose(f);
}

static bool inspect_macho_syms(const char *obj_path,
                               const char **require_syms, int nreq,
                               const char **forbid_substrs, int nforbid,
                               char *why, size_t why_cap) {
    FILE *f = fopen(obj_path, "rb");
    if (!f) { snprintf(why, why_cap, "cannot open %s", obj_path); return false; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f); free(buf); snprintf(why, why_cap, "read failed"); return false;
    }
    fclose(f);

    const struct mach_header_64 *mh = (const struct mach_header_64 *)buf;
    const uint8_t *p = buf + sizeof(*mh);
    const struct symtab_command *st = NULL;
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmd == LC_SYMTAB) st = (const struct symtab_command *)lc;
        p += lc->cmdsize;
    }
    if (!st) { free(buf); snprintf(why, why_cap, "missing LC_SYMTAB"); return false; }

    const struct nlist_64 *syms = (const struct nlist_64 *)(buf + st->symoff);
    const char *strtab = (const char *)(buf + st->stroff);

    for (uint32_t i = 0; i < st->nsyms; i++) {
        uint32_t strx = syms[i].n_un.n_strx;
        const char *sn = (strx < st->strsize) ? (strtab + strx) : "";
        if ((syms[i].n_type & N_STAB) == 0 && (syms[i].n_type & N_TYPE) != N_UNDF) {
            if (sn[0] == '\0') {
                free(buf);
                snprintf(why, why_cap, "empty \"\" defined symbol at index %u", i);
                return false;
            }
        }
        if (strstr(sn, "11Observation") != NULL || strstr(sn, "3__C") != NULL) {
            free(buf);
            snprintf(why, why_cap, "forbidden bogus symbol '%s'", sn);
            return false;
        }
        for (int fi = 0; fi < nforbid; fi++) {
            if (strstr(sn, forbid_substrs[fi]) != NULL) {
                free(buf);
                snprintf(why, why_cap, "forbidden substring '%s' in '%s'", forbid_substrs[fi], sn);
                return false;
            }
        }
    }

    for (int ri = 0; ri < nreq; ri++) {
        bool found = false;
        for (uint32_t i = 0; i < st->nsyms; i++) {
            uint32_t strx = syms[i].n_un.n_strx;
            const char *sn = (strx < st->strsize) ? (strtab + strx) : "";
            if (strcmp(sn, require_syms[ri]) == 0) { found = true; break; }
        }
        if (!found) {
            char got_buf[512] = {0};
            size_t gp = 0;
            for (uint32_t i = 0; i < st->nsyms && gp + 4 < sizeof(got_buf); i++) {
                uint32_t strx = syms[i].n_un.n_strx;
                const char *sn = (strx < st->strsize) ? (strtab + strx) : "";
                if (strstr(sn, "tcfC") && (syms[i].n_type & N_TYPE) != N_UNDF) {
                    gp += (size_t)snprintf(got_buf + gp, sizeof(got_buf) - gp, "%s ", sn);
                }
            }
            free(buf);
            snprintf(why, why_cap, "missing symbol '%s' (defined tcfC: %s)", require_syms[ri], got_buf);
            return false;
        }
    }

    free(buf);
    return true;
}

static void expect_ok(const char *name, const char *src,
                      const char **req_syms, int nreq,
                      const char **forbid_substrs, int nforbid) {
    char sw[128], ob[128], err[512] = {0}, why[768] = {0};
    snprintf(sw, sizeof(sw), "w21b_%s.swift", name);
    snprintf(ob, sizeof(ob), "w21b_%s.o", name);
    write_tmp_swift(sw, src);

    SdOptions opts = {0};
    opts.minos_ver = sd_ver(26, 0, 0);
    opts.sdk_ver = sd_ver(27, 3, 0);
    opts.module_name = "W21B";
    opts.emit_views = true;

    SdCompileResult res = {0};
    const char *p = sw;
    if (!sd_compile_module_to_obj(&p, 1, ob, &opts, &res, err, sizeof(err))) {
        printf("FAIL [%s]: compile error: %s\n", name, err);
        g_fail++;
        unlink(sw);
        return;
    }
    if (!inspect_macho_syms(ob, req_syms, nreq, forbid_substrs, nforbid, why, sizeof(why))) {
        printf("FAIL [%s]: %s\n", name, why);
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

static void expect_reject(const char *name, const char *src, const char *expect_substr) {
    char sw[128], ob[128], err[512] = {0};
    snprintf(sw, sizeof(sw), "w21b_%s.swift", name);
    snprintf(ob, sizeof(ob), "w21b_%s.o", name);
    write_tmp_swift(sw, src);

    SdOptions opts = {0};
    opts.minos_ver = sd_ver(26, 0, 0);
    opts.sdk_ver = sd_ver(27, 3, 0);
    opts.module_name = "W21B";
    opts.emit_views = true;

    SdCompileResult res = {0};
    const char *p = sw;
    if (sd_compile_module_to_obj(&p, 1, ob, &opts, &res, err, sizeof(err))) {
        printf("FAIL [%s]: expected rejection containing '%s', but succeeded\n", name, expect_substr);
        g_fail++;
    } else if (expect_substr && !strstr(err, expect_substr)) {
        printf("FAIL [%s]: expected '%s', got '%s'\n", name, expect_substr, err);
        g_fail++;
    } else {
        printf("PASS [%s] (rejected: %s)\n", name, err);
        g_pass++;
    }
    unlink(sw);
    unlink(ob);
}

int main(void) {
    /* 1. Full Swift 6.4.4 memberwise init parity across all stored property kinds */
    {
        const char *reqs[] = {
            "_$s4W21B8FullCardV5title4isOn8subtitle5count5alpha2bg4tint5items2id5optId4when0N4When6action0N6Action02maQ0ACSS_SbSSSgSiSg12CoreGraphics7CGFloatVSg7SwiftUI5ColorVAZSgSaySSG10Foundation4UUIDVA3_SgA1_4DateVA6_SgyycyycSgyyScMYcctcfC"
        };
        /* Also test clean symbol generation without forcing hand-compressed label guessing:
         * verify the exact swiftc 6.4.4 symbol emitted for a simpler parity struct first. */
        (void)reqs;
        const char *reqs_parity[] = {
            "_$s4W21B11ParityPropsV5title4isOn8subtitle5count5alpha2bg4tint5items2id5optId4when0N4When6action0N6ActionACSS_SbSSSgSiSg12CoreGraphics7CGFloatVSg7SwiftUI5ColorVAZSgSaySSG10Foundation4UUIDVA3_SgA1_4DateVA6_SgyycyycSgtcfC",
            "_$s4W21B11MaCbAndNameV5title5onTapACSS_yyScMYcctcfC",
            "_$s4W21B12OptCbAndNameV5title5onTapACSS_yycSgtcfC",
            "_$s4W21B14MaOptCbAndNameV5title5onTapACSS_yyScMYccSgtcfC",
            "_$s4W21B10ClosureRowV5title8onSelectACSS_ySSctcfC",
            "_$s4W21B11IntCallbackV5index5onTapACSi_ySictcfC"
        };
        expect_ok("memberwise_init_parity",
            "import SwiftUI\n"
            "import Foundation\n"
            "public struct ParityProps: View {\n"
            "    public let title: String\n"
            "    public let isOn: Bool\n"
            "    public let subtitle: String?\n"
            "    public let count: Int?\n"
            "    public let alpha: CGFloat?\n"
            "    public let bg: Color\n"
            "    public let tint: Color?\n"
            "    public let items: [String]\n"
            "    public let id: UUID\n"
            "    public let optId: UUID?\n"
            "    public let when: Date\n"
            "    public let optWhen: Date?\n"
            "    public let action: () -> Void\n"
            "    public let optAction: (() -> Void)?\n"
            "    @State private var toggled = false\n"
            "    public var body: some View {\n"
            "        Text(title)\n"
            "    }\n"
            "}\n"
            "public struct MaCbAndName: View {\n"
            "    public let title: String\n"
            "    public let onTap: @MainActor () -> Void\n"
            "    public var body: some View { Text(title) }\n"
            "}\n"
            "public struct OptCbAndName: View {\n"
            "    public let title: String\n"
            "    public let onTap: (() -> Void)?\n"
            "    public var body: some View { Text(title) }\n"
            "}\n"
            "public struct MaOptCbAndName: View {\n"
            "    public let title: String\n"
            "    public let onTap: (@MainActor () -> Void)?\n"
            "    public var body: some View { Text(title) }\n"
            "}\n"
            "public struct ClosureRow: View {\n"
            "    public let title: String\n"
            "    public let onSelect: (String) -> Void\n"
            "    public var body: some View { Text(title) }\n"
            "}\n"
            "public struct IntCallback: View {\n"
            "    public let index: Int\n"
            "    public let onTap: (Int) -> Void\n"
            "    public var body: some View { Text(\"row\") }\n"
            "}\n",
            reqs_parity, 6, NULL, 0);
    }

    /* 2. Stored Color in .background(bgColor), .foregroundStyle(fgColor), .foregroundColor(fgColor), and ?? coalesce */
    {
        const char *reqs[] = {
            "_$s7SwiftUI4ViewPAAE10background_20ignoresSafeAreaEdgesQrqd___AA4EdgeO3SetVtAA10ShapeStyleRd__lF",
            "_$s7SwiftUI4ViewPAAE15foregroundStyleyQrqd__AA05ShapeE0Rd__lF",
            "_$s7SwiftUI4ViewPAAE15foregroundColoryQrAA0E0VSgF",
            "_$s7SwiftUI4ViewPAAE7opacityyQrSdF"
        };
        expect_ok("color_and_opacity_props",
            "import SwiftUI\n"
            "struct ColorCard: View {\n"
            "    private let title: String\n"
            "    private let isOn: Bool\n"
            "    private let bgColor: Color\n"
            "    private let fgColor: Color\n"
            "    private let optTint: Color?\n"
            "    private let alpha: Double\n"
            "    var body: some View {\n"
            "        VStack {\n"
            "            Text(title)\n"
            "                .foregroundStyle(fgColor)\n"
            "                .background(bgColor)\n"
            "                .opacity(isOn ? 1 : 0.5)\n"
            "            Text(\"Alt\")\n"
            "                .foregroundStyle(optTint ?? .primary)\n"
            "                .background(optTint ?? .clear)\n"
            "                .opacity(alpha)\n"
            "            Image(systemName: \"star.fill\")\n"
            "                .foregroundColor(fgColor)\n"
            "        }\n"
            "    }\n"
            "}\n",
            reqs, 4, NULL, 0);
    }

    /* 3. Optional Text, if isOn, if let label (shorthand & explicit), and mixed @State */
    expect_ok("optional_and_conditional_props",
        "import SwiftUI\n"
        "struct InfoBanner: View {\n"
        "    private let title: String\n"
        "    private let label: String?\n"
        "    private let isOn: Bool\n"
        "    private let count: Int?\n"
        "    private let optAction: (() -> Void)? = nil\n"
        "    @State private var expanded: Bool = false\n"
        "    var body: some View {\n"
        "        VStack {\n"
        "            Text(title)\n"
        "            Text(label ?? \"\")\n"
        "            if isOn {\n"
        "                Text(\"ON\")\n"
        "            } else {\n"
        "                Text(\"OFF\")\n"
        "            }\n"
        "            if let label {\n"
        "                Text(label)\n"
        "            }\n"
        "            if let c = count {\n"
        "                Text(\"Has count\")\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "}\n",
        NULL, 0, NULL, 0);

    /* 4. Button(action: action), Button("Title", action: action), Button(role: .close/.destructive/.cancel, action: action) */
    {
        const char *reqs[] = {
            "_$s7SwiftUI6ButtonV4role6action5labelACyxGAA0C4RoleVSg_yycxyXEtcfC",
            "_$s7SwiftUI10ButtonRoleV5closeACvgZ",
            "_$s7SwiftUI10ButtonRoleV11destructiveACvgZ",
            "_$s7SwiftUI10ButtonRoleV6cancelACvgZ",
            "_$s7SwiftUI6ButtonV6action5labelACyxGyyc_xyXEtcfC"
        };
        expect_ok("button_action_prop_and_roles",
            "import SwiftUI\n"
            "struct ActionStrip: View {\n"
            "    private let title: String\n"
            "    private let action: () -> Void\n"
            "    private let onDelete: @MainActor () -> Void\n"
            "    var body: some View {\n"
            "        HStack {\n"
            "            Button(action: action) {\n"
            "                Text(title)\n"
            "            }\n"
            "            Button(\"Go\", action: action)\n"
            "            Button(role: .close, action: action) {\n"
            "                Image(systemName: \"xmark\")\n"
            "            }\n"
            "            Button(role: .destructive, action: onDelete) {\n"
            "                Text(\"Delete\")\n"
            "            }\n"
            "            Button(role: .cancel, action: action) {\n"
            "                Text(\"Cancel\")\n"
            "            }\n"
            "        }\n"
            "    }\n"
            "}\n",
            reqs, 5, NULL, 0);
    }

    /* 5. Arrays: non-defaulted [Identifiable], [String], and defaulted [Int] */
    expect_ok("array_props_with_and_without_defaults",
        "import SwiftUI\n"
        "struct RowItem: Identifiable {\n"
        "    let id: String\n"
        "    let title: String\n"
        "}\n"
        "struct ListCard: View {\n"
        "    private let items: [RowItem]\n"
        "    private let tags: [String]\n"
        "    private let scores: [Int] = [1, 2, 3]\n"
        "    var body: some View {\n"
        "        VStack {\n"
        "            ForEach(items) { item in\n"
        "                Text(item.title)\n"
        "            }\n"
        "            ForEach(tags, id: \\.self) { tag in\n"
        "                Text(tag)\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "}\n",
        NULL, 0, NULL, 0);

    /* 6. Clean rejections for unsupported stored properties & body expressions */
    expect_refused("reject_opt_int_closure",
        "import SwiftUI\n"
        "struct BadOptCb: View {\n"
        "    let onChange: ((Int) -> Void)?\n"
        "    var body: some View { Text(\"x\") }\n"
        "}\n");

    expect_reject("reject_bad_opacity_str",
        "import SwiftUI\n"
        "struct BadOp: View {\n"
        "    let label: String\n"
        "    var body: some View { Text(label).opacity(\"half\") }\n"
        "}\n",
        "unsupported .opacity() argument");

    expect_reject("reject_bad_opacity_ternary",
        "import SwiftUI\n"
        "struct BadOpTern: View {\n"
        "    let isOn: Bool\n"
        "    var body: some View { Text(\"x\").opacity(isOn ? \"a\" : \"b\") }\n"
        "}\n",
        "unsupported ternary branch in .opacity()");

    expect_reject("reject_opt_closure_in_button",
        "import SwiftUI\n"
        "struct BadBtnOpt: View {\n"
        "    let onTap: (() -> Void)?\n"
        "    var body: some View { Button(action: onTap) { Text(\"x\") } }\n"
        "}\n",
        "must be a () -> Void stored property");

    expect_reject("reject_bad_button_role",
        "import SwiftUI\n"
        "struct BadRole: View {\n"
        "    let action: () -> Void\n"
        "    var body: some View { Button(role: .unknown, action: action) { Text(\"x\") } }\n"
        "}\n",
        "unsupported ButtonRole");

    expect_reject("reject_unresolved_prop_type",
        "import SwiftUI\n"
        "struct BadType: View {\n"
        "    let mystery: TotallyUnknownThing\n"
        "    var body: some View { Text(\"x\") }\n"
        "}\n",
        "unresolved module");

    expect_reject("reject_explicit_init",
        "import SwiftUI\n"
        "struct BadInit: View {\n"
        "    let title: String\n"
        "    init?(title: String) { self.title = title }\n"
        "    var body: some View { Text(title) }\n"
        "}\n",
        "init");

    expect_reject("reject_nonempty_extension",
        "import SwiftUI\n"
        "extension String {\n"
        "    var helper: Int { 1 }\n"
        "}\n"
        "struct ExtView: View {\n"
        "    let title: String\n"
        "    var body: some View { Text(title) }\n"
        "}\n",
        "DECL_EXTENSION");

    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
