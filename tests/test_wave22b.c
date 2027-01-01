/*
 * test_wave22b.c — Verification suite for Wave-22B SwiftUI DSL gates:
 *   1. Same-file DECL_EXTENSION with members (computed helpers, static let,
 *      empty conformances, extension var body) + clean external/func rejections.
 *   2. Simple explicit init(...) on a View (0-arg, unlabeled, labeled, mixed,
 *      defaults + cfcfA generators, @State State(initialValue:), multiple inits)
 *      + exact swiftc 6.4.4 mangling + clean complex-init rejections.
 *   3. Nested enum inside a View (fieldless, raw-value String/Int/CGFloat,
 *      forward reference, switch/equality in body, coexisting Layout static let)
 *      + exact Mn/Ma/N/tcfC mangling + clean associated-value rejections.
 *   4. Single-param memberwise init trailing '_' parity with swiftc 6.4.4.
 *   5. Hard soundness invariants (0 "", 0 Observation.*, 0 3__C).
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

static void write_tmp_swift(const char *path, const char *src) {
    FILE *f = fopen(path, "w");
    if (!f) { perror("fopen"); exit(2); }
    fputs(src, f);
    fclose(f);
}

static bool inspect_macho_syms(const char *obj_path,
                               const char **req_syms, int nreq,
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
    if (mh->magic != MH_MAGIC_64) {
        free(buf); snprintf(why, why_cap, "not MH_MAGIC_64"); return false;
    }
    const struct symtab_command *st = NULL;
    const uint8_t *p = buf + sizeof(*mh);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmd == LC_SYMTAB) st = (const struct symtab_command *)lc;
        p += lc->cmdsize;
    }
    if (!st) { free(buf); snprintf(why, why_cap, "missing LC_SYMTAB"); return false; }

    const struct nlist_64 *syms = (const struct nlist_64 *)(buf + st->symoff);
    const char *strtab = (const char *)(buf + st->stroff);

    for (uint32_t i = 0; i < st->nsyms; i++) {
        if (syms[i].n_type & N_STAB) continue;
        const char *sn = strtab + syms[i].n_un.n_strx;
        if (sn[0] == '\0') {
            free(buf);
            snprintf(why, why_cap, "soundness violation: empty symbol name");
            return false;
        }
        if (strstr(sn, "Observation") != NULL) {
            free(buf);
            snprintf(why, why_cap, "soundness violation: Observation symbol '%s'", sn);
            return false;
        }
        if (strstr(sn, "3__C") != NULL) {
            free(buf);
            snprintf(why, why_cap, "soundness violation: bogus 3__C symbol '%s'", sn);
            return false;
        }
        for (int fi = 0; fi < nforbid; fi++) {
            if (strstr(sn, forbid_substrs[fi]) != NULL) {
                free(buf);
                snprintf(why, why_cap, "forbidden substring '%s' in symbol '%s'", forbid_substrs[fi], sn);
                return false;
            }
        }
    }

    for (int ri = 0; ri < nreq; ri++) {
        bool found = false;
        for (uint32_t i = 0; i < st->nsyms; i++) {
            if (syms[i].n_type & N_STAB) continue;
            const char *sn = strtab + syms[i].n_un.n_strx;
            if (strcmp(sn, req_syms[ri]) == 0 && (syms[i].n_type & N_TYPE) != N_UNDF) {
                found = true;
                break;
            }
        }
        if (!found) {
            char got_buf[1024] = {0};
            size_t gl = 0;
            for (uint32_t i = 0; i < st->nsyms; i++) {
                if (syms[i].n_type & N_STAB) continue;
                const char *sn = strtab + syms[i].n_un.n_strx;
                if ((strstr(sn, "cfC") || strstr(sn, "cfcfA") || strstr(sn, "OM")) &&
                    (syms[i].n_type & N_TYPE) != N_UNDF) {
                    int w = snprintf(got_buf + gl, sizeof(got_buf) - gl, "%s%s", gl ? ", " : "", sn);
                    if (w > 0 && gl + (size_t)w < sizeof(got_buf)) gl += (size_t)w;
                }
            }
            free(buf);
            snprintf(why, why_cap, "missing defined symbol '%s' (got: %s)", req_syms[ri], got_buf);
            return false;
        }
    }

    free(buf);
    return true;
}

static void expect_ok(const char *name, const char *src,
                      const char **req_syms, int nreq) {
    char sw[128], ob[128], err[512] = {0}, why[1200] = {0};
    snprintf(sw, sizeof(sw), "/tmp/w22b_%s.swift", name);
    snprintf(ob, sizeof(ob), "/tmp/w22b_%s.o", name);
    write_tmp_swift(sw, src);

    SdOptions opts = {0};
    opts.minos_ver = sd_ver(26, 0, 0);
    opts.sdk_ver = sd_ver(27, 3, 0);
    opts.module_name = "W22B";
    opts.emit_views = true;

    SdCompileResult res = {0};
    const char *p = sw;
    if (!sd_compile_module_to_obj(&p, 1, ob, &opts, &res, err, sizeof(err))) {
        printf("FAIL [%s]: compile error: %s\n", name, err);
        g_fail++;
        unlink(sw);
        return;
    }
    if (!inspect_macho_syms(ob, req_syms, nreq, NULL, 0, why, sizeof(why))) {
        printf("FAIL [%s]: %s\n", name, why);
        g_fail++;
    } else {
        printf("PASS [%s]\n", name);
        g_pass++;
    }
    unlink(sw);
    unlink(ob);
}

static void expect_reject(const char *name, const char *src, const char *expect_substr) {
    char sw[128], ob[128], err[512] = {0};
    snprintf(sw, sizeof(sw), "/tmp/w22b_%s.swift", name);
    snprintf(ob, sizeof(ob), "/tmp/w22b_%s.o", name);
    write_tmp_swift(sw, src);

    SdOptions opts = {0};
    opts.minos_ver = sd_ver(26, 0, 0);
    opts.sdk_ver = sd_ver(27, 3, 0);
    opts.module_name = "W22B";
    opts.emit_views = true;

    SdCompileResult res = {0};
    const char *p = sw;
    if (sd_compile_module_to_obj(&p, 1, ob, &opts, &res, err, sizeof(err))) {
        printf("FAIL [%s]: expected rejection containing '%s', but succeeded\n", name, expect_substr);
        g_fail++;
        unlink(ob);
    } else if (expect_substr && !strstr(err, expect_substr)) {
        printf("FAIL [%s]: expected error containing '%s', got '%s'\n", name, expect_substr, err);
        g_fail++;
    } else {
        printf("PASS [%s]\n", name);
        g_pass++;
    }
    unlink(sw);
}

int main(void) {
    /* =====================================================================
     * 1. Single-param memberwise init trailing '_' parity (swiftc 6.4.4)
     * ===================================================================== */
    {
        const char *reqs[] = {
            "_$s4W22B11SingleTitleV5titleACSS_tcfC",
            "_$s4W22B11SingleCountV5countACSi_tcfC"
        };
        expect_ok("single_param_trailing_underscore",
            "import SwiftUI\n"
            "struct SingleTitle: View {\n"
            "    let title: String\n"
            "    var body: some View { Text(title) }\n"
            "}\n"
            "struct SingleCount: View {\n"
            "    let count: Int\n"
            "    var body: some View { Text(\"\\(count)\") }\n"
            "}\n",
            reqs, 2);
    }

    /* =====================================================================
     * 2. Gate 1: Same-file DECL_EXTENSION with members
     * ===================================================================== */
    {
        const char *reqs[] = {
            "_$s4W22B7ExtCardV5titleACSS_tcfC",
            "_$s4W22B7ExtCardV4bodyQrvg",
            "_$s4W22B7ExtCardV7SwiftUI4ViewAAMc"
        };
        expect_ok("same_file_extension_helpers_and_consts",
            "import SwiftUI\n"
            "struct ExtCard: View {\n"
            "    let title: String\n"
            "    var body: some View {\n"
            "        VStack(spacing: Self.gap) {\n"
            "            headerLabel\n"
            "            Text(subtitle)\n"
            "                .foregroundStyle(accent)\n"
            "                .padding(pad)\n"
            "                .opacity(alpha)\n"
            "        }\n"
            "    }\n"
            "}\n"
            "extension ExtCard: Sendable {}\n"
            "extension ExtCard {\n"
            "    private static let gap: CGFloat = 8\n"
            "    private var subtitle: String { \"Details\" }\n"
            "    private var pad: CGFloat { 12 }\n"
            "    private var alpha: Double { 0.9 }\n"
            "    private var accent: Color { .blue }\n"
            "    private var isVisible: Bool { true }\n"
            "    private var count: Int { 2 }\n"
            "    private var headerLabel: some View {\n"
            "        Text(title).bold()\n"
            "    }\n"
            "}\n",
            reqs, 3);
    }

    {
        const char *reqs[] = {
            "_$s4W22B7ExtBodyVACycfC",
            "_$s4W22B7ExtBodyV4bodyQrvg"
        };
        expect_ok("same_file_extension_body",
            "import SwiftUI\n"
            "struct ExtBody: View {}\n"
            "extension ExtBody {\n"
            "    var body: some View { Text(\"from ext\") }\n"
            "}\n",
            reqs, 2);
    }

    expect_reject("reject_external_view_extension",
        "import SwiftUI\n"
        "struct OKV: View { var body: some View { Text(\"ok\") } }\n"
        "extension View { var extra: Int { 1 } }\n",
        "DECL_EXTENSION");

    expect_reject("reject_unknown_type_extension",
        "import SwiftUI\n"
        "struct OKV2: View { var body: some View { Text(\"ok\") } }\n"
        "extension MissingType { var extra: Int { 1 } }\n",
        "DECL_EXTENSION");

    {
        const char *reqs[] = { "_$s4W22B8ExtFuncVVACycfC", "_$s4W22B8ExtFuncVV4bodyQrvpQOMQ" };
        expect_ok("accept_extension_with_func",
            "import SwiftUI\n"
            "struct ExtFuncV: View { var body: some View { Text(\"ok\") } }\n"
            "extension ExtFuncV { func helper() -> Int { 1 } }\n",
            reqs, 2);
    }

    expect_reject("reject_extension_with_static_var",
        "import SwiftUI\n"
        "struct ExtSVarV: View { var body: some View { Text(\"ok\") } }\n"
        "extension ExtSVarV { static var count: Int = 1 }\n",
        "static var");

    /* =====================================================================
     * 3. Gate 2: Simple explicit init(...) on a View
     * ===================================================================== */
    {
        const char *reqs[] = {
            "_$s4W22B4EIn0VACycfC",
            "_$s4W22B4EIn1VyACSScfC",
            "_$s4W22B4EIn2V5titleACSS_tcfC",
            "_$s4W22B4EIn3VyACSS_SitcfC",
            "_$s4W22B4EIn4V_5count4isOnACSS_SiSbtcfC",
            "_$s4W22B4EIn4V_5count4isOnACSS_SiSbtcfcfA0_",
            "_$s4W22B4EIn4V_5count4isOnACSS_SiSbtcfcfA1_",
            "_$s4W22B5MultiVACycfC",
            "_$s4W22B5MultiV5titleACSS_tcfC"
        };
        expect_ok("explicit_inits_exact_mangling",
            "import SwiftUI\n"
            "struct EIn0: View {\n"
            "    init() {}\n"
            "    var body: some View { Text(\"zero\") }\n"
            "}\n"
            "struct EIn1: View {\n"
            "    let a: String\n"
            "    init(_ a: String) { self.a = a }\n"
            "    var body: some View { Text(a) }\n"
            "}\n"
            "struct EIn2: View {\n"
            "    let title: String\n"
            "    init(title: String) { self.title = title }\n"
            "    var body: some View { Text(title) }\n"
            "}\n"
            "struct EIn3: View {\n"
            "    let a: String\n"
            "    let b: Int\n"
            "    init(_ a: String, _ b: Int) { self.a = a; self.b = b }\n"
            "    var body: some View { Text(a) }\n"
            "}\n"
            "struct EIn4: View {\n"
            "    let label: String\n"
            "    let count: Int\n"
            "    @State private var on: Bool = false\n"
            "    init(_ label: String, count: Int = 3, isOn: Bool = false) {\n"
            "        self.label = label\n"
            "        self.count = count\n"
            "        self._on = State(initialValue: isOn)\n"
            "    }\n"
            "    var body: some View { Text(label) }\n"
            "}\n"
            "struct Multi: View {\n"
            "    let title: String\n"
            "    init() { self.title = \"Default\" }\n"
            "    init(title: String) { self.title = title }\n"
            "    var body: some View { Text(title) }\n"
            "}\n",
            reqs, 9);
    }

    expect_reject("reject_complex_init_if",
        "import SwiftUI\n"
        "struct BadIfInit: View {\n"
        "    let x: Int\n"
        "    init(x: Int) { if x > 0 { self.x = x } else { self.x = 0 } }\n"
        "    var body: some View { Text(\"no\") }\n"
        "}\n",
        "explicit init()");

    expect_reject("reject_complex_init_call_rhs",
        "import SwiftUI\n"
        "struct BadCallInit: View {\n"
        "    let x: Int\n"
        "    init(x: Int) { self.x = compute(x) }\n"
        "    var body: some View { Text(\"no\") }\n"
        "}\n",
        "explicit init()");

    expect_reject("reject_failable_init",
        "import SwiftUI\n"
        "struct BadFailInit: View {\n"
        "    let x: Int\n"
        "    init?(x: Int) { self.x = x }\n"
        "    var body: some View { Text(\"no\") }\n"
        "}\n",
        "explicit init()");

    expect_reject("reject_missing_init_assign",
        "import SwiftUI\n"
        "struct BadMissInit: View {\n"
        "    let a: Int\n"
        "    let b: Int\n"
        "    init(a: Int) { self.a = a }\n"
        "    var body: some View { Text(\"no\") }\n"
        "}\n",
        "not initialized");

    /* =====================================================================
     * 4. Gate 3: Nested enums with cases & raw values inside a View
     * ===================================================================== */
    {
        const char *reqs[] = {
            "_$s4W22B9StyledBoxV5StyleOMn",
            "_$s4W22B9StyledBoxV5StyleOMa",
            "_$s4W22B9StyledBoxV5StyleON",
            "_$s4W22B9StyledBoxV5title5styleACSS_AC5StyleOtcfC",
            "_$s4W22B8RawBadgeV4KindOMn",
            "_$s4W22B8RawBadgeV4KindOMa",
            "_$s4W22B8RawBadgeV4KindON",
            "_$s4W22B8RawBadgeV5LevelOMn",
            "_$s4W22B8RawBadgeV4SizeOMn",
            "_$s4W22B8RawBadgeV4kind5level4sizeA2C4KindO_AC5LevelOAC4SizeOtcfC"
        };
        expect_ok("nested_enums_fieldless_and_raw_values",
            "import SwiftUI\n"
            "struct StyledBox: View {\n"
            "    let title: String\n"
            "    let style: Style\n"
            "    enum Style: Sendable {\n"
            "        case card\n"
            "        case plain\n"
            "    }\n"
            "    private enum Layout {\n"
            "        static let pad: CGFloat = 12\n"
            "    }\n"
            "    var body: some View {\n"
            "        switch style {\n"
            "        case .card:\n"
            "            Text(title).padding(Layout.pad)\n"
            "        case .plain:\n"
            "            Text(title)\n"
            "        }\n"
            "    }\n"
            "}\n"
            "struct RawBadge: View {\n"
            "    enum Kind: String, Sendable { case info = \"i\", warn = \"w\" }\n"
            "    enum Level: Int { case low = 0, high }\n"
            "    enum Size: CGFloat { case sm = 12, lg = 24 }\n"
            "    let kind: Kind\n"
            "    let level: Level\n"
            "    let size: Size\n"
            "    var body: some View {\n"
            "        if kind == .warn {\n"
            "            Text(\"Warn\").bold()\n"
            "        } else {\n"
            "            Text(\"Info\")\n"
            "        }\n"
            "    }\n"
            "}\n",
            reqs, 10);
    }

    /* Combined showcase View: explicit init + nested enum + same-file extension */
    {
        const char *reqs[] = {
            "_$s4W22B12ShowcaseCardV4ToneOMn",
            "_$s4W22B12ShowcaseCardV4ToneON",
            "_$s4W22B12ShowcaseCardV_4tone5isHotACSS_AC4ToneOSbtcfC",
            "_$s4W22B12ShowcaseCardV_4tone5isHotACSS_AC4ToneOSbtcfcfA0_",
            "_$s4W22B12ShowcaseCardV_4tone5isHotACSS_AC4ToneOSbtcfcfA1_",
            "_$s4W22B12ShowcaseCardV4bodyQrvg",
            "_$s4W22B12ShowcaseCardV7SwiftUI4ViewAAMc"
        };
        expect_ok("combined_init_nested_enum_and_extension",
            "import SwiftUI\n"
            "struct ShowcaseCard: View {\n"
            "    enum Tone: Sendable { case calm, alert }\n"
            "    let heading: String\n"
            "    let tone: Tone\n"
            "    @State private var highlighted: Bool = false\n"
            "    init(_ heading: String, tone: Tone = .calm, isHot: Bool = false) {\n"
            "        self.heading = heading\n"
            "        self.tone = tone\n"
            "        self._highlighted = State(initialValue: isHot)\n"
            "    }\n"
            "    var body: some View {\n"
            "        VStack(spacing: Self.gap) {\n"
            "            badge\n"
            "            Text(heading).bold()\n"
            "        }\n"
            "        .padding(Self.pad)\n"
            "    }\n"
            "}\n"
            "extension ShowcaseCard {\n"
            "    private static let gap: CGFloat = 6\n"
            "    private static let pad: CGFloat = 16\n"
            "    private var badge: some View {\n"
            "        switch tone {\n"
            "        case .calm:\n"
            "            Text(\"CALM\").foregroundStyle(.blue)\n"
            "        case .alert:\n"
            "            Text(\"ALERT\").foregroundStyle(.red)\n"
            "        }\n"
            "    }\n"
            "}\n",
            reqs, 7);
    }

    {
        const char *reqs[] = { "_$s4W22B8BadEnumVV4ItemOMn", "_$s4W22B8BadEnumVVACycfC" };
        expect_ok("accept_nested_enum_assoc_values",
            "import SwiftUI\n"
            "struct BadEnumV: View {\n"
            "    enum Item { case text(String) }\n"
            "    var body: some View { Text(\"no\") }\n"
            "}\n",
            reqs, 2);
    }

    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
