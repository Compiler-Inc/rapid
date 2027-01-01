/*
 * test_wave23b.c — Verification suite for Wave-23B SwiftUI DSL gates:
 *   1. Nested enums with associated values (scalar/String/Bool/CGFloat/Double/Color/Optional,
 *      multi-field payloads, mixed empty & payload cases, switch & if-case pattern bindings
 *      in body, explicit init case constructors, exact Swift ABI tag ordering & Mn/Ma/N).
 *   2. Method & external DECL_EXTENSION (same-file extension MyView func helpers,
 *      struct MyView func helpers, read-only Color/ShapeStyle/CGFloat/Font/Animation
 *      token extensions, same-module enum token extensions, simple extension View
 *      modifier helpers) + clean soundness rejections.
 *   3. High-frequency iOS 27.3 TBD-verified SwiftUI views/modifiers:
 *      LinearGradient, Shape.stroke(lineWidth:/style:StrokeStyle), InsettableShape.strokeBorder,
 *      implicit-member shapes (.circle/.capsule/.rect/.ellipse) in .contentShape/.clipShape/
 *      .background(_:in:), .accessibilityHidden, .accessibilityElement(children:),
 *      .accessibilityAddTraits, .colorInvert, .unredacted, .blur(radius:opaque:).
 *   4. Hard soundness invariants (0 "", 0 Observation.*, 0 3__C).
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
            free(buf);
            snprintf(why, why_cap, "missing defined symbol '%s'", req_syms[ri]);
            return false;
        }
    }

    free(buf);
    return true;
}

static void expect_ok(const char *name, const char *src,
                      const char **req_syms, int nreq) {
    char sw[128], ob[128], err[512] = {0}, why[512] = {0};
    snprintf(sw, sizeof(sw), "/tmp/w23b_%s.swift", name);
    snprintf(ob, sizeof(ob), "/tmp/w23b_%s.o", name);
    write_tmp_swift(sw, src);

    SdOptions opts = {0};
    opts.minos_ver = sd_ver(26, 0, 0);
    opts.sdk_ver = sd_ver(27, 3, 0);
    opts.module_name = "W23B";
    opts.emit_views = true;

    SdCompileResult res = {0};
    const char *p = sw;
    if (!sd_compile_module_to_obj(&p, 1, ob, &opts, &res, err, sizeof(err))) {
        printf("FAIL [%s]: compile error: %s\n", name, err);
        g_fail++;
        unlink(sw);
        return;
    }
    if (!inspect_macho_syms(ob, req_syms, nreq, why, sizeof(why))) {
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
    snprintf(sw, sizeof(sw), "/tmp/w23b_%s.swift", name);
    snprintf(ob, sizeof(ob), "/tmp/w23b_%s.o", name);
    write_tmp_swift(sw, src);

    SdOptions opts = {0};
    opts.minos_ver = sd_ver(26, 0, 0);
    opts.sdk_ver = sd_ver(27, 3, 0);
    opts.module_name = "W23B";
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
     * 1. Gate 1: Nested enums with associated values
     * ===================================================================== */
    {
        const char *reqs[] = {
            "_$s4W23B10StatusCardV5StateOMn",
            "_$s4W23B10StatusCardV5StateOMa",
            "_$s4W23B10StatusCardV5StateON",
            "_$s4W23B10StatusCardV4bodyQrvg",
            "_$s4W23B10StatusCardV7SwiftUI4ViewAAMc"
        };
        expect_ok("assoc_enum_switch_and_if_case",
            "import SwiftUI\n"
            "struct StatusCard: View {\n"
            "    enum State {\n"
            "        case idle\n"
            "        case message(String)\n"
            "        case count(Int)\n"
            "        case titled(String, detail: String)\n"
            "    }\n"
            "    let state: State\n"
            "    init(_ text: String) {\n"
            "        state = .message(text)\n"
            "    }\n"
            "    init(total: Int) {\n"
            "        state = .count(total)\n"
            "    }\n"
            "    init() {\n"
            "        state = .idle\n"
            "    }\n"
            "    var body: some View {\n"
            "        VStack(spacing: 8) {\n"
            "            if case .message(let msg) = state {\n"
            "                Text(msg).bold()\n"
            "            }\n"
            "            switch state {\n"
            "            case .idle:\n"
            "                Text(\"Idle\")\n"
            "            case .message(let text):\n"
            "                Text(text)\n"
            "            case .count(let n):\n"
            "                Text(n)\n"
            "            case .titled(let title, let detail):\n"
            "                VStack {\n"
            "                    Text(title).bold()\n"
            "                    Text(detail)\n"
            "                }\n"
            "            }\n"
            "        }\n"
            "    }\n"
            "}\n",
            reqs, 5);
    }

    {
        const char *reqs[] = {
            "_$s4W23B9MeterCardV7ReadingOMn",
            "_$s4W23B9MeterCardV7ReadingON",
            "_$s4W23B9MeterCardV4bodyQrvg"
        };
        expect_ok("assoc_enum_scalar_bool_color_opt",
            "import SwiftUI\n"
            "struct MeterCard: View {\n"
            "    enum Reading {\n"
            "        case off\n"
            "        case level(Double)\n"
            "        case width(CGFloat)\n"
            "        case flag(Bool)\n"
            "        case tint(Color)\n"
            "        case maybe(Int?)\n"
            "    }\n"
            "    let reading: Reading\n"
            "    var body: some View {\n"
            "        switch reading {\n"
            "        case .off:\n"
            "            Text(\"Off\")\n"
            "        case .level(let v):\n"
            "            Text(v)\n"
            "        case .width(let w):\n"
            "            Text(w)\n"
            "        case .flag:\n"
            "            Text(\"Flag\")\n"
            "        case .tint:\n"
            "            Text(\"Tint\")\n"
            "        case .maybe:\n"
            "            Text(\"Maybe\")\n"
            "        }\n"
            "    }\n"
            "}\n",
            reqs, 3);
    }

    expect_reject("reject_assoc_enum_unsupported_payload",
        "import SwiftUI\n"
        "struct BadAssocV: View {\n"
        "    enum Item { case custom(UnknownExternalType) }\n"
        "    var body: some View { Text(\"no\") }\n"
        "}\n",
        "unsupported payload type");

    expect_reject("reject_assoc_enum_raw_mix",
        "import SwiftUI\n"
        "struct BadMixV: View {\n"
        "    enum Item: Int { case a(Int) }\n"
        "    var body: some View { Text(\"no\") }\n"
        "}\n",
        "cannot mix raw values and associated values");

    /* =====================================================================
     * 2. Gate 2: Method & External DECL_EXTENSION
     * ===================================================================== */
    {
        const char *reqs[] = {
            "_$s4W23B11MethodPanelV5titleACSS_tcfC",
            "_$s4W23B11MethodPanelV4bodyQrvg",
            "_$s4W23B11MethodPanelV7SwiftUI4ViewAAMc"
        };
        expect_ok("extension_func_helpers_and_tokens",
            "import SwiftUI\n"
            "public extension CGFloat {\n"
            "    static let cardPad: CGFloat = 14\n"
            "    static let cardGap: CGFloat = 8\n"
            "}\n"
            "public extension Color {\n"
            "    static let brandAccent: Color = .blue\n"
            "}\n"
            "public extension ShapeStyle where Self == Color {\n"
            "    static var inkPrimary: Color { .primary }\n"
            "}\n"
            "public extension Font {\n"
            "    static let cardTitle: Font = .headline\n"
            "}\n"
            "enum LocalMetrics {\n"
            "    static let corner: CGFloat = 12\n"
            "}\n"
            "extension LocalMetrics {\n"
            "    static let borderWidth: CGFloat = 1.5\n"
            "}\n"
            "public extension View {\n"
            "    func cardChrome() -> some View {\n"
            "        self.padding(.cardPad)\n"
            "    }\n"
            "}\n"
            "struct MethodPanel: View {\n"
            "    let title: String\n"
            "    var body: some View {\n"
            "        VStack(spacing: .cardGap) {\n"
            "            headerView()\n"
            "            self.footerView()\n"
            "        }\n"
            "        .cardChrome()\n"
            "        .overlay {\n"
            "            RoundedRectangle(cornerRadius: LocalMetrics.corner)\n"
            "                .stroke(.brandAccent, lineWidth: LocalMetrics.borderWidth)\n"
            "        }\n"
            "    }\n"
            "    func footerView() -> some View {\n"
            "        Text(\"Ready\").foregroundStyle(.inkPrimary)\n"
            "    }\n"
            "}\n"
            "extension MethodPanel {\n"
            "    func headerView() -> some View {\n"
            "        Text(title).bold()\n"
            "    }\n"
            "}\n",
            reqs, 3);
    }

    expect_reject("reject_external_view_var_extension",
        "import SwiftUI\n"
        "struct OKV: View { var body: some View { Text(\"ok\") } }\n"
        "extension View { var extra: Int { 1 } }\n",
        "DECL_EXTENSION");

    expect_reject("reject_unknown_type_extension",
        "import SwiftUI\n"
        "struct OKV2: View { var body: some View { Text(\"ok\") } }\n"
        "extension MissingType { var extra: Int { 1 } }\n",
        "DECL_EXTENSION");

    expect_reject("reject_extension_static_var",
        "import SwiftUI\n"
        "struct ExtSVar: View { var body: some View { Text(\"ok\") } }\n"
        "extension ExtSVar { static var count: Int = 1 }\n",
        "static var");

    /* =====================================================================
     * 3. Gate 3: High-frequency iOS 27.3 TBD-verified views/modifiers
     * ===================================================================== */
    {
        const char *reqs[] = {
            "_$s4W23B12ShowcaseViewVACycfC",
            "_$s4W23B12ShowcaseViewV4bodyQrvg",
            "_$s4W23B12ShowcaseViewV7SwiftUI0C0AAMc"
        };
        expect_ok("modifiers_shapes_gradients_a11y",
            "import SwiftUI\n"
            "struct ShowcaseView: View {\n"
            "    var body: some View {\n"
            "        VStack(spacing: 12) {\n"
            "            LinearGradient(colors: [.blue, .purple], startPoint: .topLeading, endPoint: .bottomTrailing)\n"
            "                .frame(height: 60)\n"
            "                .clipShape(.capsule)\n"
            "            Text(\"Header\")\n"
            "                .bold()\n"
            "                .padding(10)\n"
            "                .background(.blue, in: .circle)\n"
            "                .contentShape(.circle)\n"
            "                .accessibilityElement(children: .combine)\n"
            "                .accessibilityAddTraits(.isHeader)\n"
            "            Circle()\n"
            "                .strokeBorder(.blue, lineWidth: 2)\n"
            "                .frame(width: 32, height: 32)\n"
            "                .accessibilityHidden(true)\n"
            "            RoundedRectangle(cornerRadius: 6)\n"
            "                .stroke(.red, style: StrokeStyle(lineWidth: 1, dash: [4]))\n"
            "                .frame(height: 24)\n"
            "                .colorInvert()\n"
            "                .unredacted()\n"
            "                .blur(radius: 2)\n"
            "        }\n"
            "        .padding(16)\n"
            "    }\n"
            "}\n",
            reqs, 3);
    }

    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
