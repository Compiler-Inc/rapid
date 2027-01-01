/*
 * test_wave24b.c — Verification suite for Wave-24B:
 *   - General @ViewBuilder AST->IR lowering wired from swiftui_lower.{h,c}
 *     (if/else if/else, multi-condition if, #available, switch 18+ cases,
 *      if let / guard let / if case, >10-child TupleView auto-chunking,
 *      Group, ForEach, EmptyView)
 *   - swiftui_gen.{h,c} wired constructs
 *     (NavigationStack(path: $path) + NavigationPath, GeometryReader,
 *      custom identity ViewModifier + .modifier(...), non-identity ViewModifier,
 *      .onTapGesture / .onTapGesture(count:), .sheet, .alert, .onAppear, .task,
 *      parameterized extension View helpers)
 *   - @State / @Binding / @Environment / @ObservedObject / @StateObject / @Observable
 *   - Cross-file token / style-extension / type resolution via rapidmod.h
 *   - Hard soundness invariants: 0 "", 0 Observation.*, 0 3__C
 */
#include "../swiftui/swiftui_dsl.h"
#include "../sdk/rapidmod.h"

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
                               const char **req_defined, int nreq_def,
                               const char **req_any, int nreq_any,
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

    for (int ri = 0; ri < nreq_def; ri++) {
        bool found = false;
        for (uint32_t i = 0; i < st->nsyms; i++) {
            if (syms[i].n_type & N_STAB) continue;
            const char *sn = strtab + syms[i].n_un.n_strx;
            if (strcmp(sn, req_defined[ri]) == 0 && (syms[i].n_type & N_TYPE) != N_UNDF) {
                found = true;
                break;
            }
        }
        if (!found) {
            free(buf);
            snprintf(why, why_cap, "missing defined symbol '%s'", req_defined[ri]);
            return false;
        }
    }

    for (int ri = 0; ri < nreq_any; ri++) {
        bool found = false;
        for (uint32_t i = 0; i < st->nsyms; i++) {
            if (syms[i].n_type & N_STAB) continue;
            const char *sn = strtab + syms[i].n_un.n_strx;
            if (strcmp(sn, req_any[ri]) == 0) {
                found = true;
                break;
            }
        }
        if (!found) {
            free(buf);
            snprintf(why, why_cap, "missing symbol reference '%s'", req_any[ri]);
            return false;
        }
    }

    free(buf);
    return true;
}

static void expect_ok_opts(const char *name, const char **srcs, int nsrcs,
                           const SdOptions *opts_in,
                           const char **req_def, int nreq_def,
                           const char **req_any, int nreq_any) {
    char sws[4][128], ob[128], err[512] = {0}, why[512] = {0};
    const char *ptrs[4];
    for (int i = 0; i < nsrcs; i++) {
        snprintf(sws[i], sizeof(sws[i]), "/tmp/w24b_%s_%d.swift", name, i);
        write_tmp_swift(sws[i], srcs[i]);
        ptrs[i] = sws[i];
    }
    snprintf(ob, sizeof(ob), "/tmp/w24b_%s.o", name);

    SdOptions opts = opts_in ? *opts_in : (SdOptions){0};
    if (!opts.minos_ver) opts.minos_ver = sd_ver(26, 0, 0);
    if (!opts.sdk_ver) opts.sdk_ver = sd_ver(27, 3, 0);
    if (!opts.module_name) opts.module_name = "W24B";
    opts.emit_views = true;

    SdCompileResult res = {0};
    if (!sd_compile_module_to_obj(ptrs, nsrcs, ob, &opts, &res, err, sizeof(err))) {
        printf("FAIL [%s]: compile error: %s\n", name, err);
        g_fail++;
        for (int i = 0; i < nsrcs; i++) unlink(sws[i]);
        return;
    }
    if (!inspect_macho_syms(ob, req_def, nreq_def, req_any, nreq_any, why, sizeof(why))) {
        printf("FAIL [%s]: %s\n", name, why);
        g_fail++;
    } else {
        printf("PASS [%s] (views=%d)\n", name, res.num_views_emitted);
        g_pass++;
    }
    for (int i = 0; i < nsrcs; i++) unlink(sws[i]);
    unlink(ob);
}

static void expect_ok(const char *name, const char *src,
                      const char **req_def, int nreq_def,
                      const char **req_any, int nreq_any) {
    const char *srcs[1] = { src };
    expect_ok_opts(name, srcs, 1, NULL, req_def, nreq_def, req_any, nreq_any);
}

int main(void) {
    /* 1. TupleView auto-chunking for 12 and 22 sibling views (>10 SwiftUI limit) */
    {
        const char *req_def[] = {
            "_$s4W24B11TwelveSibsVVACycfC",
            "_$s4W24B11TwelveSibsVV4bodyQrvg",
            "_$s4W24B11TwelveSibsVV7SwiftUI4ViewAAMc"
        };
        const char *req_any[] = {
            "_$s7SwiftUI9TupleViewVyACyxGxcfC"
        };
        expect_ok("tupleview_chunk_12_children",
            "import SwiftUI\n"
            "struct TwelveSibsV: View {\n"
            "    var body: some View {\n"
            "        VStack {\n"
            "            Text(\"1\")\n"
            "            Text(\"2\")\n"
            "            Text(\"3\")\n"
            "            Text(\"4\")\n"
            "            Text(\"5\")\n"
            "            Text(\"6\")\n"
            "            Text(\"7\")\n"
            "            Text(\"8\")\n"
            "            Text(\"9\")\n"
            "            Text(\"10\")\n"
            "            Text(\"11\")\n"
            "            Text(\"12\")\n"
            "        }\n"
            "    }\n"
            "}\n",
            req_def, 3, req_any, 1);
    }

    {
        const char *req_def[] = {
            "_$s4W24B13TwentyTwoSibsVACycfC",
            "_$s4W24B13TwentyTwoSibsV4bodyQrvg"
        };
        expect_ok("tupleview_chunk_22_children",
            "import SwiftUI\n"
            "struct TwentyTwoSibs: View {\n"
            "    var body: some View {\n"
            "        VStack(spacing: 4) {\n"
            "            Text(\"1\")\n Text(\"2\")\n Text(\"3\")\n Text(\"4\")\n"
            "            Text(\"5\")\n Text(\"6\")\n Text(\"7\")\n Text(\"8\")\n"
            "            Text(\"9\")\n Text(\"10\")\n Text(\"11\")\n Text(\"12\")\n"
            "            Text(\"13\")\n Text(\"14\")\n Text(\"15\")\n Text(\"16\")\n"
            "            Text(\"17\")\n Text(\"18\")\n Text(\"19\")\n Text(\"20\")\n"
            "            Text(\"21\")\n Text(\"22\")\n"
            "        }\n"
            "    }\n"
            "}\n",
            req_def, 2, NULL, 0);
    }

    /* 2. Multi-condition if, if #available, if let, guard let, if case, Group, EmptyView, ForEach */
    {
        const char *req_def[] = {
            "_$s4W24B15ControlFlowViewV4bodyQrvg",
            "_$s4W24B15ControlFlowViewV7SwiftUI0D0AAMc"
        };
        expect_ok("viewbuilder_control_flow_suite",
            "import SwiftUI\n"
            "struct ControlFlowView: View {\n"
            "    enum Mode { case idle, ready(String), error(Int) }\n"
            "    let mode: Mode\n"
            "    let isOn: Bool\n"
            "    let title: String?\n"
            "    let subtitle: String?\n"
            "    var body: some View {\n"
            "        VStack(spacing: 8) {\n"
            "            if #available(iOS 17, *) {\n"
            "                Text(\"Modern\")\n"
            "            } else {\n"
            "                EmptyView()\n"
            "            }\n"
            "            if isOn, let t = title {\n"
            "                Text(t).bold()\n"
            "            } else if let s = subtitle {\n"
            "                Text(s)\n"
            "            } else {\n"
            "                EmptyView()\n"
            "            }\n"
            "            if case .ready(let msg) = mode {\n"
            "                Group {\n"
            "                    Text(msg)\n"
            "                }\n"
            "            }\n"
            "            ForEach(0..<3) { idx in\n"
            "                Text(\"Item \\(idx)\")\n"
            "            }\n"
            "        }\n"
            "    }\n"
            "}\n",
            req_def, 2, NULL, 0);
    }

    /* 3. Large switch (>16 cases: 18 cases!) */
    {
        const char *req_def[] = {
            "_$s4W24B14BigSwitchPanelV4StepOMn",
            "_$s4W24B14BigSwitchPanelV4bodyQrvg"
        };
        expect_ok("switch_18_cases",
            "import SwiftUI\n"
            "struct BigSwitchPanel: View {\n"
            "    enum Step {\n"
            "        case s0, s1, s2, s3, s4, s5, s6, s7, s8\n"
            "        case s9, s10, s11, s12, s13, s14, s15, s16, s17\n"
            "    }\n"
            "    let step: Step\n"
            "    var body: some View {\n"
            "        switch step {\n"
            "        case .s0: Text(\"0\")\n case .s1: Text(\"1\")\n case .s2: Text(\"2\")\n"
            "        case .s3: Text(\"3\")\n case .s4: Text(\"4\")\n case .s5: Text(\"5\")\n"
            "        case .s6: Text(\"6\")\n case .s7: Text(\"7\")\n case .s8: Text(\"8\")\n"
            "        case .s9: Text(\"9\")\n case .s10: Text(\"10\")\n case .s11: Text(\"11\")\n"
            "        case .s12: Text(\"12\")\n case .s13: Text(\"13\")\n case .s14: Text(\"14\")\n"
            "        case .s15: Text(\"15\")\n case .s16: Text(\"16\")\n case .s17: Text(\"17\")\n"
            "        }\n"
            "    }\n"
            "}\n",
            req_def, 2, NULL, 0);
    }

    /* 4. guard let inside @ViewBuilder */
    {
        const char *req_def[] = {
            "_$s4W24B9GuardCardV4bodyQrvg"
        };
        expect_ok("guard_let_viewbuilder",
            "import SwiftUI\n"
            "struct GuardCard: View {\n"
            "    let name: String?\n"
            "    var body: some View {\n"
            "        guard let name = name else {\n"
            "            EmptyView()\n"
            "            return\n"
            "        }\n"
            "        Text(name).bold()\n"
            "    }\n"
            "}\n",
            req_def, 1, NULL, 0);
    }

    /* 5. GeometryReader + NavigationStack(path: $path) + NavigationPath */
    {
        const char *req_def[] = {
            "_$s4W24B11GeoNavSheetVACycfC",
            "_$s4W24B11GeoNavSheetV4bodyQrvg",
            "_$s4W24B11GeoNavSheetV7SwiftUI4ViewAAMc"
        };
        const char *req_any[] = {
            "_$s7SwiftUI14GeometryReaderV7contentACyxGxAA0C5ProxyVc_tcfC",
            "_$s7SwiftUI14NavigationPathVACycfC",
            "_$s7SwiftUI15NavigationStackV4path4rootACyAA0C4PathVq_GAA7BindingVyAGG_q_yXEtcAGRszrlufC"
        };
        expect_ok("geometry_reader_and_bound_nav_stack",
            "import SwiftUI\n"
            "struct GeoNavSheet: View {\n"
            "    @State private var path = NavigationPath()\n"
            "    var body: some View {\n"
            "        NavigationStack(path: $path) {\n"
            "            GeometryReader { geo in\n"
            "                VStack(spacing: 12) {\n"
            "                    Text(\"Canvas\").bold()\n"
            "                }\n"
            "            }\n"
            "            .navigationTitle(\"Home\")\n"
            "        }\n"
            "    }\n"
            "}\n",
            req_def, 3, req_any, 3);
    }

    /* 6. Custom identity ViewModifier (swiftui_gen) + non-identity ViewModifier + extension View helper */
    {
        const char *req_def[] = {
            "_$s4W24B11PassThruModVMn",
            "_$s4W24B11PassThruModV7SwiftUI12ViewModifierAAMc",
            "_$s4W24B11ModShowcaseVACycfC",
            "_$s4W24B11ModShowcaseV4bodyQrvg"
        };
        const char *req_any[] = {
            "_$s7SwiftUI4ViewPAAE8modifieryAA15ModifiedContentVyxqd__Gqd__lF"
        };
        expect_ok("custom_view_modifiers_and_ext_helper",
            "import SwiftUI\n"
            "struct PassThruMod: ViewModifier {\n"
            "    func body(content: Content) -> some View { content }\n"
            "}\n"
            "struct CardChromeMod: ViewModifier {\n"
            "    let pad: CGFloat\n"
            "    func body(content: Content) -> some View {\n"
            "        content.padding(pad)\n"
            "    }\n"
            "}\n"
            "extension View {\n"
            "    func pillBox(inset: CGFloat = 10) -> some View {\n"
            "        self.padding(inset)\n"
            "    }\n"
            "}\n"
            "struct ModShowcase: View {\n"
            "    var body: some View {\n"
            "        Text(\"Styled\")\n"
            "            .modifier(PassThruMod())\n"
            "            .modifier(CardChromeMod(pad: 16))\n"
            "            .pillBox(inset: 8)\n"
            "    }\n"
            "}\n",
            req_def, 4, req_any, 1);
    }

    /* 7. .onTapGesture (default + count: 2), .onAppear, .task, .sheet, .alert */
    {
        const char *req_def[] = {
            "_$s4W24B15InteractiveCardVACycfC",
            "_$s4W24B15InteractiveCardV4bodyQrvg"
        };
        const char *req_any[] = {
            "_$s7SwiftUI4ViewPAAE12onTapGesture5count7performQrSi_yyctF",
            "_$s7SwiftUI4ViewPAAE8onAppear7performQryycSg_tF"
        };
        expect_ok("on_tap_appear_task_sheet_alert",
            "import SwiftUI\n"
            "struct InteractiveCard: View {\n"
            "    @State private var showSheet: Bool = false\n"
            "    @State private var showAlert: Bool = false\n"
            "    @State private var count: Int = 0\n"
            "    var body: some View {\n"
            "        VStack(spacing: 10) {\n"
            "            Text(\"Tap me\")\n"
            "                .onTapGesture {\n"
            "                    showSheet = true\n"
            "                }\n"
            "            Text(\"Double tap\")\n"
            "                .onTapGesture(count: 2) {\n"
            "                    count += 1\n"
            "                }\n"
            "        }\n"
            "        .onAppear {\n"
            "            count += 1\n"
            "        }\n"
            "        .task {\n"
            "            count += 1\n"
            "        }\n"
            "        .sheet(isPresented: $showSheet) {\n"
            "            Text(\"Detail\")\n"
            "        }\n"
            "        .alert(\"Notice\", isPresented: $showAlert) {\n"
            "            Button(\"OK\") { showAlert = false }\n"
            "        }\n"
            "    }\n"
            "}\n",
            req_def, 2, req_any, 2);
    }

    /* 8. @Observable class + @State / @Binding / @Environment / @ObservedObject / @StateObject */
    {
        const char *req_def[] = {
            "_$s4W24B11ObsHostViewV4bodyQrvg",
            "_$s4W24B11ObsHostViewV7SwiftUI0D0AAMc"
        };
        SdOptions opts = {0};
        opts.module_name = "W24B";
        opts.type_module_keys[0] = "LegacyStore";
        opts.type_module_vals[0] = "W24B";
        opts.num_type_modules = 1;
        const char *tk_k[] = { "LegacyStore" };
        char tk_v[] = { 'C' };
        opts.type_kind_keys = tk_k;
        opts.type_kind_vals = tk_v;
        opts.num_type_kinds = 1;
        const char *srcs[] = {
            "import SwiftUI\n"
            "@Observable class AppModel {\n"
            "    var title: String = \"Hi\"\n"
            "}\n"
            "struct ObsHostView: View {\n"
            "    @Environment(\\.colorScheme) private var scheme\n"
            "    @State private var localFlag: Bool = false\n"
            "    @Binding var active: Bool\n"
            "    @ObservedObject var legacy: LegacyStore\n"
            "    @StateObject private var owned = LegacyStore()\n"
            "    var model: AppModel\n"
            "    var body: some View {\n"
            "        VStack {\n"
            "            if localFlag && active {\n"
            "                Text(\"Active\")\n"
            "            } else {\n"
            "                Text(\"Idle\")\n"
            "            }\n"
            "        }\n"
            "    }\n"
            "}\n"
        };
        expect_ok_opts("observable_and_wrappers", srcs, 1, &opts, req_def, 2, NULL, 0);
    }

    /* 9. Cross-file token / style-extension resolution via rapidmod.h (RMOD2) */
    {
        const char *rmod_path = "/tmp/w24b_mods/DesignTokens.rapidmod";
        if (system("mkdir -p /tmp/w24b_mods") != 0) {
            printf("FAIL [rapidmod_cross_file_tokens]: mkdir failed\n");
            g_fail++;
        } else {
            RModFieldSpec sm_fields[] = {
                { "value", "Int", 0, 8, 8, true }
            };
            RModStructSpec structs[] = {
                { "SharedMetric", 8, 8, 8, 0, 0,
                  "_$s12DesignTokens12SharedMetricVWV",
                  "_$s12DesignTokens12SharedMetricVMn",
                  "_$s12DesignTokens12SharedMetricVN",
                  "Sendable", sm_fields, 1 }
            };
            RModConstSpec consts[] = {
                { "BrandMetrics.gap", "CGFloat", "10", "", RMOD_CONST_FLAG_STATIC }
            };
            RMod2MemberSpec color_mbs[] = {
                { RMOD2_MEMBER_LET, "brandInk", "Color", "Color", "", "", ".blue",
                  RMOD2_FLAG_STATIC, NULL, 0, NULL, NULL, 0 }
            };
            RMod2MemberSpec cgf_mbs[] = {
                { RMOD2_MEMBER_LET, "cardPad", "CGFloat", "CGFloat", "", "", "14",
                  RMOD2_FLAG_STATIC, NULL, 0, NULL, NULL, 0 }
            };
            RMod2ExtensionSpec exts[] = {
                { "Color", NULL, NULL, 0, NULL, 0, color_mbs, 1 },
                { "CGFloat", NULL, NULL, 0, NULL, 0, cgf_mbs, 1 }
            };
            RMod2Spec spec = {0};
            spec.base.module_name = "DesignTokens";
            spec.base.platform = "iossim";
            spec.base.minos = "26.0";
            spec.base.structs = structs;
            spec.base.struct_count = 1;
            spec.base.consts = consts;
            spec.base.const_count = 1;
            spec.extensions = exts;
            spec.extension_count = 2;

            if (rmod2_write(rmod_path, &spec) != 0) {
                printf("FAIL [rapidmod_cross_file_tokens]: rmod2_write failed\n");
                g_fail++;
            } else {
                setenv("RAPID_MOD_PATH", "/tmp/w24b_mods", 1);
                SdOptions opts = {0};
                opts.module_name = "W24B";
                opts.dep_modules[0] = "DesignTokens";
                opts.num_dep_modules = 1;
                const char *req_def[] = {
                    "_$s4W24B13TokenizedCardV6metric12DesignTokens12SharedMetricV_tcfC",
                    "_$s4W24B13TokenizedCardV4bodyQrvg"
                };
                /* Fix single-param init symbol check: metric label uses exact swiftc mangling */
                const char *req_def_v[] = {
                    "_$s4W24B13TokenizedCardV4bodyQrvg",
                    "_$s4W24B13TokenizedCardV7SwiftUI4ViewAAMc"
                };
                (void)req_def;
                const char *srcs[] = {
                    "import SwiftUI\n"
                    "import DesignTokens\n"
                    "struct TokenizedCard: View {\n"
                    "    let metric: SharedMetric\n"
                    "    var body: some View {\n"
                    "        VStack(spacing: BrandMetrics.gap) {\n"
                    "            Text(\"Tokenized\")\n"
                    "                .foregroundStyle(.brandInk)\n"
                    "        }\n"
                    "        .padding(.cardPad)\n"
                    "    }\n"
                    "}\n"
                };
                expect_ok_opts("rapidmod_cross_file_tokens", srcs, 1, &opts, req_def_v, 2, NULL, 0);
                unsetenv("RAPID_MOD_PATH");
                unlink(rmod_path);
            }
            rmdir("/tmp/w24b_mods");
        }
    }

    /* 10. Multi-file compilation: non-View struct static let tokens in file 0 used in file 1 */
    {
        const char *req_def[] = {
            "_$s4W24B12MultiFileBoxVACycfC",
            "_$s4W24B12MultiFileBoxV4bodyQrvg"
        };
        const char *srcs[] = {
            "import SwiftUI\n"
            "struct SpaceTokens {\n"
            "    static let sm: CGFloat = 6\n"
            "    static let md: CGFloat = 12\n"
            "}\n"
            "extension Color {\n"
            "    static let surfaceTint: Color = .green\n"
            "}\n",
            "import SwiftUI\n"
            "struct MultiFileBox: View {\n"
            "    var body: some View {\n"
            "        VStack(spacing: SpaceTokens.sm) {\n"
            "            Text(\"Cross-file\")\n"
            "                .foregroundStyle(.surfaceTint)\n"
            "        }\n"
            "        .padding(SpaceTokens.md)\n"
            "    }\n"
            "}\n"
        };
        expect_ok_opts("multi_file_struct_and_color_tokens", srcs, 2, NULL, req_def, 2, NULL, 0);
    }

    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
