/*
 * test_import.c: dcl_can_import. `test_import <sdk> <target> <list>` compares it with the answers of the stock compiler that
 * imports.sh wrote. Without arguments a small SDK is written first.
 */
#include "prelude.h"

#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

static bool add_file(OneCx *cx, const char *root, const char *path, const char *text) {
    const char *whole = one_printf(cx->arena, "%s/%s", root, path);
    for (const char *p = whole + strlen(root) + 1; (p = strchr(p, '/')); p++) {
        if (mkdir(one_printf(cx->arena, "%.*s", (int)(p - whole), whole), 0755) != 0 && errno != EEXIST) return false;
    }
    FILE *f = fopen(whole, "w");
    if (!f) return false;
    const bool written = fputs(text, f) >= 0;
    return fclose(f) == 0 && written;
}

static const char *answer(OneCx *cx, const char *name, const char *version) {
    bool yes = false;
    const bool underlying = version && *version == '_';
    if (!dcl_can_import(cx, sv_from_cstr(name), underlying ? version + 1 : version, underlying, &yes)) return "not known";
    return yes ? "yes" : "no";
}

#define MODULES "System/Library/Frameworks/"
#define FLAGS "// swift-interface-format-version: 1.0\n// swift-module-flags: -target x -user-module-version 8.2.11.1.401 -module-name N\nimport A\n"
static const struct { const char *path, *text; } k_files[] = {
    {"sdk/usr/lib/swift/Both.swiftmodule/arm64-apple-ios-simulator.swiftinterface", ""},
    {"sdk/usr/lib/swift/Desktop.swiftmodule/arm64-apple-macos.swiftinterface", ""},
    {"sdk/usr/lib/swift/Numbered.swiftmodule/arm64-apple-ios-simulator.swiftinterface", FLAGS},
    {"sdk/usr/lib/swift/Extended.swiftmodule/arm64e-apple-ios-simulator.swiftinterface", FLAGS},
    {"sdk/usr/lib/swift/Closed.swiftmodule/arm64-apple-ios-simulator.swiftmodule", ""},
    {"sdk/" MODULES "Views.framework/Views.tbd", "--- !tapi-tbd\ntbd-version:     4\ncurrent-version: 3.1\nexports:\n"},
    {"sdk/" MODULES "Notes.framework/Notes.tbd", "--- !tapi-tbd\nexports:\n--- !tapi-tbd\ncurrent-version: 7\n"},
    {"sdk/" MODULES "Views.framework/Modules/module.modulemap", "framework module Views [system] { umbrella header \"Views.h\" export * }"},
    {"sdk/" MODULES "Bare.framework/Headers/Bare.h", ""},
    {"sdk/usr/include/module.modulemap", "// module Quoted {}\n/* module Hidden {} */\nextern module Sound \"sound.modulemap\"\n"
                                         "extern module Gone \"gone.modulemap\"\nmodule Plain { header \"a.h\" module Inner { } }\n"
                                         "module \"Text\" [system] { }\nmodule OnlyCxx { requires cplusplus header \"b.h\" }\n"},
    {"sdk/usr/include/sound.modulemap", "module Other { }\nmodule Sound { module Parts { requires objc module Deep { } }\n"
                                      " explicit module Mute { requires !swift module Low { } } extern module File \"file.modulemap\" module * { } }\n"},
    {"sdk/" MODULES "Old.framework/Modules/module.modulemap", "framework module Old { requires !swift }"},
    {"sdk/" MODULES "Notes.framework/Modules/module.modulemap", "framework module Notes { requires objc, swift module * { } }\n"
                                                                "framework module NotesPrivate { }"},
    {"sdk/" MODULES "Notes.framework/Modules/module.private.modulemap", "framework module Notes_Private { module Secret { } }\n"},
    {"sdk/" MODULES "Feat.framework/Modules/module.modulemap", "framework module Feat { requires !exclavekit, !macabi, !maccatalyst\n"
                                                               "  module Blocks { requires blocks }\n  module Neon { requires arm, neon }\n"
                                                               "  module Win { requires arm64 requires windows }\n  module Cl { requires opencl }\n}\n"},
    {"sdk/usr/lib/swift/shims/module.modulemap", "module ShimsInSdk { }\n"},
    {"sdk/usr/include/file.modulemap", "module Sound.File { module Name { } }\n"},
    {"sdk/usr/include/deep/module.modulemap", "module Deep { }\n"},
    {"mine/Kit.swiftmodule", ""}, {"mine/Direct.swiftinterface", FLAGS}, {"mine/c/module.modulemap", "module Helper { }"},
    {"mine/old/module.map", "module LegacyMap { }\n"}, {"maps/one.modulemap", "module Listed { }"},
    {"mine/bom/module.modulemap", "\xEF\xBB\xBFmodule BomMap { }\n"},
};
static const struct { const char *name, *version, *want; } k_checks[] = {
    {"Both", NULL, "yes"}, {"Desktop", NULL, "not known"}, {"Views", NULL, "yes"}, {"Bare", NULL, "no"}, {"Sound", NULL, "yes"},
    {"Old", NULL, "no"}, {"Notes", NULL, "yes"}, {"NotesPrivate", NULL, "yes"}, {"Notes_Private", NULL, "yes"},
    {"Notes_Private.Secret", NULL, "yes"}, {"Feat", NULL, "yes"}, {"Feat.Blocks", NULL, "yes"}, {"Feat.Neon", NULL, "yes"},
    {"Feat.Win", NULL, "no"}, {"Feat.Cl", NULL, "no"}, {"ShimsInSdk", NULL, "yes"},
    {"both", NULL, "no"}, {"views", NULL, "no"},
    {"Other", NULL, "yes"}, {"Gone", NULL, "not known"}, {"Plain", NULL, "yes"}, {"Text", NULL, "yes"}, {"Inner", NULL, "no"}, {"Parts", NULL, "no"},
    {"OnlyCxx", NULL, "not known"}, {"Deep", NULL, "yes"}, {"Quoted", NULL, "no"}, {"Hidden", NULL, "no"}, {"Kit", NULL, "yes"},
    {"Direct", NULL, "yes"}, {"Direct", "8.2", "yes"}, {"Direct", "9.0", "no"},
    {"Helper", NULL, "yes"}, {"LegacyMap", NULL, "yes"}, {"BomMap", NULL, "yes"}, {"Listed", NULL, "yes"}, {"Beside", NULL, "yes"}, {"M", NULL, "yes"}, {"Missing", NULL, "no"},
    {"Missing.Part", NULL, "no"}, {"Missing", "3.1", "no"}, {"Views", "3.1", "yes"}, {"Views", "3.1.1", "no"},
    {"Views", "_3", "yes"}, {"Views", "_4", "no"}, {"Views.Part", NULL, "no"}, {"Notes", "1.0", "yes"}, {"Notes", "2", "no"},
    {"Numbered", "8.2.11.1", "yes"}, {"Numbered", "8.2.11.1.402", "yes"}, {"Numbered", "8.2.11.2", "no"}, {"Numbered", "8.10", "no"},
    {"Numbered", "_1", "not known"}, {"Numbered.Part", NULL, "no"}, {"Extended", "8", "yes"}, {"Closed", NULL, "yes"},
    {"Closed", "1", "not known"}, {"Both", "1", "not known"}, {"Plain", "99", "yes"}, {"Beside", "1", "not known"},
    {"Sound.Parts", NULL, "yes"}, {"Sound.Parts.Deep", NULL, "yes"}, {"Sound.Parts.No", NULL, "no"}, {"Sound.Parts", "99", "yes"},
    {"Sound.Mute", NULL, "no"}, {"Sound.Mute.Low", NULL, "no"}, {"Sound.File", NULL, "yes"}, {"Sound.File.Name", NULL, "yes"},
    {"Sound.File.Other", NULL, "no"}, {"Sound.Headers", NULL, "no"}, {"M.Part", NULL, "no"}, {"M", "9", "yes"},
    {"Cxx", NULL, "not known"}, {"_Builtin_stdarg", NULL, "not known"},
};

static const struct { const char *path, *text; } k_toolchain_files[] = {
    {"Dev/Platforms/iPhoneSimulator.platform/Developer/SDKs/Sim.sdk/usr/lib/swift/SdkMod.swiftmodule/arm64-apple-ios-simulator.swiftinterface", ""},
    {"Dev/Toolchains/XcodeDefault.xctoolchain/usr/lib/swift/iphonesimulator/TcSwift.swiftmodule/arm64-apple-ios-simulator.swiftinterface", ""},
    {"Dev/Toolchains/XcodeDefault.xctoolchain/usr/lib/swift/clang/include/module.modulemap",
     "module _TcBuiltin { explicit module sub { } }\nmodule opencl_c { requires opencl }\n"},
    {"Dev/Toolchains/XcodeDefault.xctoolchain/usr/include/module.modulemap", "extern module TcBridge \"swift/b.modulemap\"\n"},
    {"Dev/Toolchains/XcodeDefault.xctoolchain/usr/include/swift/b.modulemap", "module TcBridge { }\n"},
    {"Dev/Toolchains/XcodeDefault.xctoolchain/usr/lib/swift/_TcScan/module.modulemap", "module _TcScan { }\n"},
};
static const struct { const char *name, *version, *want; } k_toolchain_checks[] = {
    {"SdkMod", NULL, "yes"}, {"TcSwift", NULL, "yes"}, {"_TcBuiltin", NULL, "yes"}, {"_TcBuiltin.sub", NULL, "yes"},
    {"_TcBuiltin.nope", NULL, "no"}, {"opencl_c", NULL, "no"}, {"TcBridge", NULL, "yes"}, {"_TcScan", NULL, "yes"},
    {"_Differentiation", NULL, "no"}, {"_NoSuchUnderscore", NULL, "no"}, {"Cxx", NULL, "no"},
};

static void by_hand(void) {
    char root[] = "/tmp/one_p03_import.XXXXXX";
    if (!CHECK(mkdtemp(root) != NULL)) return;
    OneCx *cx = one_test_cx("M");
    OneOptions *o = (OneOptions *)(uintptr_t)cx->options;
    for (size_t i = 0; i < sizeof k_files / sizeof k_files[0]; i++) CHECK(add_file(cx, root, k_files[i].path, k_files[i].text));
    const char *include = one_printf(cx->arena, "%s/mine", root), *map = one_printf(cx->arena, "%s/maps/one.modulemap", root);
    const char *image = "/build/Beside.image";
    o->sdk_path = one_printf(cx->arena, "%s/sdk", root);
    o->target = "arm64-apple-ios26.0-simulator";
    o->include_dirs = &include;
    o->module_maps = &map;
    o->module_images = &image;
    o->include_dir_count = o->module_map_count = o->module_image_count = 1;
    for (size_t i = 0; i < sizeof k_checks / sizeof k_checks[0]; i++) {
        if (!CHECK_STR(answer(cx, k_checks[i].name, k_checks[i].version), k_checks[i].want)) fprintf(stderr, "    %s\n", k_checks[i].name);
    }
    o->sdk_path = NULL;
    CHECK_STR(answer(cx, "Elsewhere", NULL), "not known");
    one_test_cx_free(cx);

    /* With a toolchain sitting beside /Platforms/, compiler and underscore modules are decided without guessing. */
    OneCx *tcx = one_test_cx("M");
    OneOptions *to = (OneOptions *)(uintptr_t)tcx->options;
    for (size_t i = 0; i < sizeof k_toolchain_files / sizeof k_toolchain_files[0]; i++)
        CHECK(add_file(tcx, root, k_toolchain_files[i].path, k_toolchain_files[i].text));
    to->sdk_path = one_printf(tcx->arena, "%s/Dev/Platforms/iPhoneSimulator.platform/Developer/SDKs/Sim.sdk", root);
    to->target = "arm64-apple-ios26.0-simulator";
    for (size_t i = 0; i < sizeof k_toolchain_checks / sizeof k_toolchain_checks[0]; i++) {
        if (!CHECK_STR(answer(tcx, k_toolchain_checks[i].name, k_toolchain_checks[i].version), k_toolchain_checks[i].want))
            fprintf(stderr, "    toolchain: %s\n", k_toolchain_checks[i].name);
    }
    for (size_t i = sizeof k_toolchain_files / sizeof k_toolchain_files[0]; i-- > 0;) {
        const char *path = one_printf(tcx->arena, "%s/%s", root, k_toolchain_files[i].path);
        (void)unlink(path);
        for (const char *slash; (slash = strrchr(path, '/')) && (size_t)(slash - path) >= strlen(root);) {
            path = one_printf(tcx->arena, "%.*s", (int)(slash - path), path);
            if (rmdir(path) != 0) break;
        }
    }
    for (size_t i = sizeof k_files / sizeof k_files[0]; i-- > 0;) {
        const char *path = one_printf(tcx->arena, "%s/%s", root, k_files[i].path);
        (void)unlink(path);
        for (const char *slash; (slash = strrchr(path, '/')) && (size_t)(slash - path) >= strlen(root);) {
            path = one_printf(tcx->arena, "%.*s", (int)(slash - path), path);
            if (rmdir(path) != 0) break;
        }
    }
    one_test_cx_free(tcx);
}

static void by_list(const char *sdk, const char *target, const char *list) {
    FILE *f = fopen(list, "r");
    char name[256], version[64], want[8];
    uint32_t right = 0, unknown = 0;
    if (!CHECK(f != NULL)) return;
    OneCx *cx = one_test_cx("M");
    OneOptions *o = (OneOptions *)(uintptr_t)cx->options;
    o->sdk_path = sdk;
    o->target = target;
    while (fscanf(f, "%255s %63s %7s", name, version, want) == 3) {
        const char *got = answer(cx, name, strcmp(version, "any") ? version : NULL);
        if (!strcmp(got, "not known")) {
            unknown++;
            printf("not known: %s %s (%s)\n", name, version, want);
        } else if (CHECK_STR(got, want)) {
            right++;
        } else {
            fprintf(stderr, "    %s %s\n", name, version);
        }
    }
    fclose(f);
    printf("%u right, %u not known\n", right, unknown);
    one_test_cx_free(cx);
}

int main(int argc, char **argv) {
    if (argc == 4) by_list(argv[1], argv[2], argv[3]);
    else by_hand();
    return check_done("modules that can be imported");
}
