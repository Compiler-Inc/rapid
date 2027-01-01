/*
 * test_wave14b.c — Verification suite for Wave-14B swiftui_dsl fixes and extensions.
 *
 * Tests:
 *   1. Unresolved $missing binding & missing binding arg regressions (0 ASan/UBSan errors)
 *   2. View with 24 stored properties (> 16, verifies SD_MAX_PROPS = 32)
 *   3. SdTypeLayout extra_layouts resolution (struct, enum, class, nontrivial, resilient)
 *   4. Expanded wrappers & stored types (@Environment keys, @EnvironmentObject, @FocusState,
 *      @AppStorage, @ScaledMetric, @Namespace, Optional<Custom>, [Custom], [K:V], Set<T>,
 *      multi-arg & async closures)
 *   5. All new SwiftUI body modifiers (.disabled, .lineLimit, .multilineTextAlignment,
 *      .fixedSize, .layoutPriority, .tint, .accessibilityLabel, .contentShape,
 *      .animation, .transition, .fullScreenCover, .alert, .confirmationDialog,
 *      .toolbar, .onChange, .task, .sheet(item:content:) fallback)
 */
#include "../swiftui/swiftui_dsl.h"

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

static void expect_fail(const char *name, const char *swift_src, const SdOptions *opts, const char *must_contain) {
    const char *src_path = "w14b_test_in.swift";
    const char *obj_path = "w14b_test_out.o";
    unlink(obj_path);
    write_tmp(src_path, swift_src);
    char err[512] = {0};
    bool ok = sd_compile_file_to_obj(src_path, obj_path, opts, err, sizeof(err));
    if (ok) {
        fprintf(stderr, "FAIL [%s]: expected failure, got success!\n", name);
        g_fail++;
    } else if (must_contain && !strstr(err, must_contain)) {
        fprintf(stderr, "FAIL [%s]: error '%s' missing '%s'\n", name, err, must_contain);
        g_fail++;
    } else {
        printf("PASS [%s]: cleanly rejected (%s)\n", name, err);
        g_pass++;
    }
    unlink(src_path);
    unlink(obj_path);
}

static void expect_ok(const char *name, const char *swift_src, const SdOptions *opts) {
    const char *src_path = "w14b_test_in.swift";
    const char *obj_path = "w14b_test_out.o";
    unlink(obj_path);
    write_tmp(src_path, swift_src);
    char err[512] = {0};
    bool ok = sd_compile_file_to_obj(src_path, obj_path, opts, err, sizeof(err));
    if (!ok) {
        fprintf(stderr, "FAIL [%s]: unexpected error: %s\n", name, err);
        g_fail++;
    } else {
        FILE *f = fopen(obj_path, "rb");
        if (!f) {
            fprintf(stderr, "FAIL [%s]: output .o missing\n", name);
            g_fail++;
        } else {
            fseek(f, 0, SEEK_END);
            long sz = ftell(f);
            fclose(f);
            if (sz < 256) {
                fprintf(stderr, "FAIL [%s]: output .o too small (%ld bytes)\n", name, sz);
                g_fail++;
            } else {
                printf("PASS [%s]: emitted %ld bytes\n", name, sz);
                g_pass++;
            }
        }
    }
    unlink(src_path);
    unlink(obj_path);
}

int main(void) {
    SdOptions base = {0};
    base.module_name = "W14BTest";
    base.emit_views = true;
    base.emit_app = true;

    /* 1. Unresolved $missing binding & missing binding arg regressions */
    expect_fail("toggle_missing_binding",
        "import SwiftUI\nstruct V: View { var body: some View { Toggle(\"On\", isOn: $missing) } }\n",
        &base, "Bool");
    expect_fail("toggle_no_isOn_arg",
        "import SwiftUI\nstruct V: View { var body: some View { Toggle(\"On\") } }\n",
        &base, "Toggle");
    expect_fail("textfield_missing_binding",
        "import SwiftUI\nstruct V: View { var body: some View { TextField(\"Name\", text: $missing) } }\n",
        &base, "String");
    expect_fail("textfield_no_text_arg",
        "import SwiftUI\nstruct V: View { var body: some View { TextField(\"Name\") } }\n",
        &base, "TextField");
    expect_fail("slider_missing_binding",
        "import SwiftUI\nstruct V: View { var body: some View { Slider(value: $missing, in: 0...1) } }\n",
        &base, "Double");
    expect_fail("slider_no_value_arg",
        "import SwiftUI\nstruct V: View { var body: some View { Slider(in: 0...1) } }\n",
        &base, "Slider");
    expect_fail("sheet_missing_binding",
        "import SwiftUI\nstruct V: View { var body: some View { Text(\"A\").sheet(isPresented: $missing) { Text(\"B\") } } }\n",
        &base, "Bool");
    expect_fail("sheet_no_arg",
        "import SwiftUI\nstruct V: View { var body: some View { Text(\"A\").sheet { Text(\"B\") } } }\n",
        &base, "sheet");
    expect_fail("child_missing_projected",
        "import SwiftUI\n"
        "struct C: View { @Binding var flag: Bool; var body: some View { Text(\"C\") } }\n"
        "struct P: View { var body: some View { C(flag: $missing) } }\n",
        &base, "$missing");
    expect_fail("fsc_missing_binding",
        "import SwiftUI\nstruct V: View { var body: some View { Text(\"A\").fullScreenCover(isPresented: $missing) { Text(\"B\") } } }\n",
        &base, "Bool");
    expect_fail("alert_missing_binding",
        "import SwiftUI\nstruct V: View { var body: some View { Text(\"A\").alert(\"T\", isPresented: $missing) { Button(\"OK\") {} } } }\n",
        &base, "Bool");
    expect_fail("confirm_missing_binding",
        "import SwiftUI\nstruct V: View { var body: some View { Text(\"A\").confirmationDialog(\"T\", isPresented: $missing) { Button(\"OK\") {} } } }\n",
        &base, "Bool");
    expect_fail("sheet_item_clean_fallback",
        "import SwiftUI\nstruct V: View { @State var sel: Int? = nil; var body: some View { Text(\"A\").sheet(item: $sel) { Text(\"B\") } } }\n",
        &base, "sheet(item:content:)");
    expect_fail("unknown_env_key_clean_error",
        "import SwiftUI\nstruct V: View { @Environment(\\.nonExistentKey) var x: Int; var body: some View { Text(\"A\") } }\n",
        &base, "nonExistentKey");

    /* 2. View with 24 stored properties (> 16, tests SD_MAX_PROPS = 32) */
    expect_ok("twenty_four_props",
        "import SwiftUI\n"
        "struct BigView: View {\n"
        "    var p0: Int = 0\n"
        "    var p1: Int = 1\n"
        "    var p2: Int = 2\n"
        "    var p3: Int = 3\n"
        "    var p4: Int = 4\n"
        "    var p5: Int = 5\n"
        "    var p6: Int = 6\n"
        "    var p7: Int = 7\n"
        "    var p8: Int = 8\n"
        "    var p9: Int = 9\n"
        "    var p10: Bool = false\n"
        "    var p11: Bool = true\n"
        "    var p12: Double = 1.5\n"
        "    var p13: Double = 2.5\n"
        "    var p14: String = \"a\"\n"
        "    var p15: String = \"b\"\n"
        "    @State var p16: Int = 16\n"
        "    @State var p17: Int = 17\n"
        "    @State var p18: Bool = false\n"
        "    @State var p19: String = \"s\"\n"
        "    var p20: Int? = nil\n"
        "    var p21: String? = \"opt\"\n"
        "    var p22: [Int] = [1, 2]\n"
        "    var p23: [String] = [\"x\", \"y\"]\n"
        "    var body: some View {\n"
        "        VStack {\n"
        "            Text(p14)\n"
        "            Text(p16, format: .number)\n"
        "            Text(p19)\n"
        "        }\n"
        "    }\n"
        "}\n",
        &base);

    /* 3. SdTypeLayout extra_layouts resolution (struct, enum, class, nontrivial, resilient) */
    SdTypeLayout layouts[] = {
        { "CustomBox",   "ExtMod", 'V', 24, 8, true,  false },
        { "CustomMode",  "ExtMod", 'O',  1, 1, false, false },
        { "CustomObj",   "ExtMod", 'C',  8, 8, true,  false },
        { "ResilientT",  "ExtMod", 'V', 16, 8, true,  true  },
    };
    SdOptions ext_opts = base;
    ext_opts.extra_layouts = layouts;
    ext_opts.num_extra_layouts = sizeof(layouts) / sizeof(layouts[0]);
    expect_ok("extra_layouts_all_kinds",
        "import SwiftUI\n"
        "struct ExtView: View {\n"
        "    var box: CustomBox\n"
        "    var mode: CustomMode\n"
        "    var obj: CustomObj\n"
        "    var res: ResilientT\n"
        "    var optBox: CustomBox?\n"
        "    var boxes: [CustomBox]\n"
        "    @State var stateBox: CustomBox\n"
        "    @Binding var bindMode: CustomMode\n"
        "    var body: some View {\n"
        "        Text(\"Extra layouts OK\")\n"
        "    }\n"
        "}\n",
        &ext_opts);

    /* 4. Expanded property wrappers & stored property types */
    expect_ok("expanded_wrappers_and_types",
        "import SwiftUI\n"
        "final class Model: ObservableObject {}\n"
        "struct WrapView: View {\n"
        "    @Environment(\\.colorScheme) var cs\n"
        "    @Environment(\\.dismiss) var dismiss\n"
        "    @Environment(\\.isEnabled) var isEnabled\n"
        "    @Environment(\\.layoutDirection) var layoutDir\n"
        "    @Environment(\\.accessibilityReduceMotion) var reduceMotion\n"
        "    @Environment(\\.dynamicTypeSize) var dynamicType\n"
        "    @Environment(\\.locale) var locale\n"
        "    @EnvironmentObject var model: Model\n"
        "    @FocusState var focused: Bool\n"
        "    @AppStorage(\"flag\") var storedFlag: Bool = false\n"
        "    @AppStorage(\"num\") var storedNum: Int = 7\n"
        "    @AppStorage(\"ratio\") var storedRatio: Double = 0.5\n"
        "    @AppStorage(\"name\") var storedName: String = \"ok\"\n"
        "    @ScaledMetric var pad: CGFloat = 12\n"
        "    @Namespace var ns\n"
        "    var map: [String: Int]\n"
        "    var dict2: Dictionary<String, Bool>\n"
        "    var tags: Set<String>\n"
        "    var multiFn: (Int, String) -> Bool\n"
        "    var asyncFn: () async -> Void\n"
        "    var body: some View {\n"
        "        Text(\"Wrappers OK\")\n"
        "    }\n"
        "}\n",
        &base);

    /* 5. All new SwiftUI body modifiers */
    expect_ok("expanded_modifiers_all",
        "import SwiftUI\n"
        "struct ModView: View {\n"
        "    @State var count: Int = 0\n"
        "    @State var showCover: Bool = false\n"
        "    @State var showAlert: Bool = false\n"
        "    @State var showDialog: Bool = false\n"
        "    @State var isDisabled: Bool = false\n"
        "    var body: some View {\n"
        "        VStack {\n"
        "            Text(\"Hello Modifiers\")\n"
        "                .lineLimit(2)\n"
        "                .multilineTextAlignment(.center)\n"
        "                .fixedSize(horizontal: true, vertical: false)\n"
        "                .layoutPriority(1.5)\n"
        "                .accessibilityLabel(\"Greeting label\")\n"
        "                .contentShape(RoundedRectangle(cornerRadius: 8))\n"
        "                .tint(.purple)\n"
        "                .transition(.opacity)\n"
        "                .animation(.easeInOut, value: count)\n"
        "                .disabled(isDisabled)\n"
        "            Button(\"Go\") {\n"
        "                count += 1\n"
        "            }\n"
        "            .disabled(false)\n"
        "        }\n"
        "        .toolbar {\n"
        "            Text(\"TB\")\n"
        "        }\n"
        "        .onChange(of: count) {\n"
        "            count += 1\n"
        "        }\n"
        "        .task {\n"
        "            count += 1\n"
        "        }\n"
        "        .fullScreenCover(isPresented: $showCover) {\n"
        "            Text(\"Full Screen\")\n"
        "        }\n"
        "        .alert(\"Notice\", isPresented: $showAlert) {\n"
        "            Button(\"OK\") {\n"
        "                showAlert = false\n"
        "            }\n"
        "        }\n"
        "        .confirmationDialog(\"Options\", isPresented: $showDialog, titleVisibility: .visible) {\n"
        "            Button(\"Done\") {\n"
        "                showDialog = false\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "}\n",
        &base);

    /* 6. LineLimit(nil), tint(nil), animation(nil), fixedSize(), transition(.scale) */
    expect_ok("expanded_modifiers_variants",
        "import SwiftUI\n"
        "struct ModVarView: View {\n"
        "    @State var n: Int = 1\n"
        "    var body: some View {\n"
        "        Text(\"Variants\")\n"
        "            .lineLimit(nil)\n"
        "            .fixedSize()\n"
        "            .tint(nil)\n"
        "            .animation(nil, value: n)\n"
        "            .transition(.scale)\n"
        "    }\n"
        "}\n",
        &base);

    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
