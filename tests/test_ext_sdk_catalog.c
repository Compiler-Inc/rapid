/* Build with sdk/sdk_catalog.c on an arm64 host that has the iOS 27.3 SDK and
 * simulator runtime. With no arguments, run everything:
 * --unit       check the lookup API and table invariants (always runs)
 * --device     compile every type for a device and compare the layouts that the
 *              compiler folds to constants
 * --runtime    compare every entry with the iOS 27.3 simulator runtime
 * --emit DIR   write both sets of Swift sources into an existing directory */
#define _DARWIN_C_SOURCE
#include "../sdk/sdk_catalog.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #c); exit(1); \
} } while (0)

/* The witness table holds eight functions, then size, stride, flags and the
 * extra inhabitant count. Each run may offset one expected column, which must
 * make every single comparison fail: that proves no column goes unchecked. */
static const char runtime_swift[] =
    "#if !compiler(>=6.4.4) || compiler(>=6.4.5)\n"
    "#error(\"the catalog describes Swift 6.4.4\")\n"
    "#endif\n"
    "import Foundation\n"
    "\n"
    "let tamper = CommandLine.arguments.count > 1 ? Int(CommandLine.arguments[1])! : 0\n"
    "var checked = 0\n"
    "var different = 0\n"
    "\n"
    "func check<T>(_ type: T.Type, _ name: String, _ mangled: String, _ size: Int, _ stride: Int,\n"
    "              _ align: Int, _ xi: Int, _ pod: Bool, _ ref: Bool, _ site: (Int, Int, Int, Int)) {\n"
    "    let meta = unsafeBitCast(type as Any.Type, to: UnsafeRawPointer.self)\n"
    "    let vwt = meta.load(fromByteOffset: -8, as: UnsafeRawPointer.self)\n"
    "    let flags = vwt.load(fromByteOffset: 80, as: UInt32.self)\n"
    "    let count = Int(vwt.load(fromByteOffset: 84, as: UInt32.self))\n"
    "    let kind = meta.load(as: UInt.self)\n"
    "    let isRef = kind == 0 || kind > 0x7ff || kind == 0x203 || kind == 0x305\n"
    "    let sizes = [MemoryLayout<T>.size, vwt.load(fromByteOffset: 64, as: Int.self), site.0]\n"
    "    let strides = [MemoryLayout<T>.stride, vwt.load(fromByteOffset: 72, as: Int.self), site.1]\n"
    "    let aligns = [MemoryLayout<T>.alignment, Int(flags & 0xff) + 1, site.2]\n"
    "    var bad: [String] = []\n"
    "    let t = { (column: Int) in tamper == column ? 1 : 0 }\n"
    "    if !sizes.allSatisfy({ $0 == size + t(1) }) { bad.append(\"size \\(sizes)\") }\n"
    "    if !strides.allSatisfy({ $0 == stride + t(2) }) { bad.append(\"stride \\(strides)\") }\n"
    "    if !aligns.allSatisfy({ $0 == align + t(3) }) { bad.append(\"alignment \\(aligns)\") }\n"
    "    if count != xi + t(4) || (count > 0) != (site.3 == site.0) {\n"
    "        bad.append(\"extra inhabitants \\(count), optional size \\(site.3)\")\n"
    "    }\n"
    "    let isPod = _isPOD(type)\n"
    "    if isPod != (pod != (tamper == 5)) || isPod != (flags & 0x10000 == 0) { bad.append(\"pod \\(isPod)\") }\n"
    "    if isRef != (ref != (tamper == 6)) || (type is AnyClass && !isRef) { bad.append(\"reference \\(isRef)\") }\n"
    "    let symbol = _mangledTypeName(type) ?? \"\"\n"
    "    if symbol != mangled + (tamper == 7 ? \"_\" : \"\") { bad.append(\"mangled \\(symbol)\") }\n"
    "    checked += 1\n"
    "    if !bad.isEmpty {\n"
    "        different += 1\n"
    "        if tamper == 0 { print(\"DIFF \\(name): \\(bad.joined(separator: \"; \"))\") }\n"
    "    }\n"
    "}\n"
    "\n"
    "/* Without a booted device, some class initializers wait for a display server.\n"
    " * Metadata does not depend on it, so report that there is no display. */\n"
    "func disableDisplays() {\n"
    "    guard let display = objc_getClass(\"CADisplay\") as? AnyClass else { return }\n"
    "    let none: @convention(block) (AnyObject) -> AnyObject? = { _ in nil }\n"
    "    for name in [\"mainDisplay\", \"displays\"] {\n"
    "        guard let method = class_getClassMethod(display, NSSelectorFromString(name)) else { continue }\n"
    "        method_setImplementation(method, imp_implementationWithBlock(none))\n"
    "    }\n"
    "}\n";

/* Losing or misfiling a row changes these counts. */
static const struct { const char *module; size_t count; } modules[] = {
    {"AVFAudio", 58},
    {"AVFoundation", 242},
    {"ActivityKit", 13},
    {"Combine", 124},
    {"CoreFoundation", 8},
    {"CoreGraphics", 52},
    {"CoreLocation", 40},
    {"CoreMedia", 12},
    {"CryptoKit", 80},
    {"MapKit", 151},
    {"OSLog", 16},
    {"Observation", 9},
    {"QuartzCore", 53},
    {"Security", 16},
    {"StoreKit", 131},
    {"UIKit", 627},
    {"UserNotifications", 33},
    {"WebKit", 117},
    {"WidgetKit", 40},
    {"os", 25},
    {"os_workgroup", 2},
};
enum { MODULE_COUNT = sizeof(modules) / sizeof(modules[0]) };

/* Exactly the other modules that sdk_catalog_find may search. The probe also
 * checks each of their entries with only the first module imported. */
static const struct { const char *module, *sees; } visible[] = {
    {"AVFAudio",
     "CoreFoundation,CoreGraphics,CoreMedia,Observation,Security,os_workgroup"},
    {"AVFoundation",
     "AVFAudio,CoreFoundation,CoreGraphics,CoreMedia,Observation,QuartzCore,Security,os_workgroup"},
    {"CoreFoundation",
     "os_workgroup"},
    {"CoreGraphics",
     "CoreFoundation,os_workgroup"},
    {"CoreLocation",
     "CoreFoundation,Observation,Security,os_workgroup"},
    {"CoreMedia",
     "CoreFoundation,CoreGraphics,Observation,Security,os_workgroup"},
    {"MapKit",
     "CoreFoundation,CoreGraphics,CoreLocation,Observation,QuartzCore,Security,UIKit,UserNotifications,os_workgroup"},
    {"OSLog",
     "CoreFoundation,Observation,Security,os,os_workgroup"},
    {"QuartzCore",
     "CoreFoundation,CoreGraphics,Observation,Security,os_workgroup"},
    {"Security",
     "CoreFoundation,os_workgroup"},
    {"StoreKit",
     "CoreFoundation,CoreGraphics,CoreLocation,Observation,QuartzCore,Security,UIKit,UserNotifications,os_workgroup"},
    {"UIKit",
     "CoreFoundation,CoreGraphics,CoreLocation,Observation,QuartzCore,Security,UserNotifications,os_workgroup"},
    {"UserNotifications",
     "CoreFoundation,Observation,Security,os_workgroup"},
    {"WebKit",
     "CoreFoundation,CoreGraphics,CoreLocation,Observation,QuartzCore,Security,UIKit,UserNotifications,os_workgroup"},
    {"WidgetKit",
     "CoreFoundation,Observation,Security,os_workgroup"},
    {"os",
     "os_workgroup"},
};

static bool is_visible(const char *module, const char *other) {
    size_t len = strlen(other);
    for (size_t i = 0; i < sizeof(visible) / sizeof(visible[0]); ++i) {
        if (strcmp(visible[i].module, module)) continue;
        for (const char *p = visible[i].sees; *p; p += strspn(p, ",")) {
            size_t n = strcspn(p, ",");
            if (n == len && !strncmp(p, other, n)) return true;
            p += n;
        }
    }
    return false;
}

static void test_table(void) {
    size_t n = sdk_catalog_count(), grouped = 0;
    CHECK(!strcmp(SDK_CATALOG_SWIFT_VERSION, "6.4.4"));
    CHECK(!sdk_catalog_at(n) && !sdk_catalog_at(SIZE_MAX));
    for (size_t i = 0; i < n; ++i) {
        const SdkCatalogEntry *e = sdk_catalog_at(i);
        CHECK(e && *e->module && *e->name && *e->mangled && e->imports);
        CHECK(sdk_catalog_find(e->module, e->name) == e);
        CHECK(sdk_catalog_find_mangled(e->mangled) == e);
        char symbol[512];
        int len = snprintf(symbol, sizeof(symbol), "$s%s", e->mangled);
        CHECK(len > 0 && (size_t)len < sizeof(symbol) && sdk_catalog_find_mangled(symbol) == e);
        symbol[len - 1] = '\0';
        CHECK(sdk_catalog_find_mangled(symbol) != e);

        uint32_t a = e->alignment;
        CHECK(a && !(a & (a - 1)));
        uint32_t stride = (e->size + a - 1) & ~(a - 1);
        CHECK(e->stride == (stride ? stride : 1));
        if (e->is_reference) {
            CHECK(e->size == 8 && a == 8 && !e->is_pod && e->is_fixed_layout);
            CHECK(e->extra_inhabitants == 0x7fffffff);
        }
        const SdkCatalogEntry *prev = i ? sdk_catalog_at(i - 1) : NULL;
        int order = prev ? strcmp(prev->module, e->module) : -1;
        CHECK(order < 0 || (!order && strcmp(prev->name, e->name) < 0));
    }
    for (size_t i = 0; i < MODULE_COUNT; ++i) {
        size_t count = 0;
        const SdkCatalogEntry *e = sdk_catalog_module(modules[i].module, &count);
        CHECK(e && e == sdk_catalog_at(grouped) && count == modules[i].count);
        CHECK(sdk_catalog_module(modules[i].module, NULL) == e);
        grouped += count;
    }
    CHECK(grouped == n);
}

static void test_lookup(void) {
    size_t count = 1;
    CHECK(!sdk_catalog_module("UIKi", &count) && !count);
    count = 1;
    CHECK(!sdk_catalog_module(NULL, &count) && !count);
    CHECK(!sdk_catalog_module("", NULL) && !sdk_catalog_module("zzz", NULL));
    CHECK(!sdk_catalog_find(NULL, "UIView") && !sdk_catalog_find("UIKit", NULL));
    CHECK(!sdk_catalog_find("UIKit", "") && !sdk_catalog_find("", "UIView"));
    CHECK(!sdk_catalog_find("UIKit", "uiview") && !sdk_catalog_find("UIKit", "UIViewX"));
    CHECK(!sdk_catalog_find("Combine", "UIView") && !sdk_catalog_find("zzz", "UIView"));
    CHECK(!sdk_catalog_find_mangled(NULL) && !sdk_catalog_find_mangled(""));
    CHECK(!sdk_catalog_find_mangled("$s") && !sdk_catalog_find_mangled("$s$sSo6UIViewC"));

    const SdkCatalogEntry *rect = sdk_catalog_find("CoreGraphics", "CGRect");
    CHECK(rect && rect->size == 32 && rect->is_pod && !strcmp(rect->mangled, "So6CGRectV"));
    CHECK(sdk_catalog_find("UIKit", "CGRect") == rect);
    CHECK(sdk_catalog_find("MapKit", "CGRect") == rect && rect->is_fixed_layout);
    const SdkCatalogEntry *view = sdk_catalog_find_mangled("$sSo6UIViewC");
    CHECK(view && view->is_reference && !strcmp(view->name, "UIView"));
    for (size_t a = 0; a < MODULE_COUNT; ++a) {
        for (size_t b = 0; b < MODULE_COUNT; ++b) {
            if (a == b) continue;
            bool sees = is_visible(modules[a].module, modules[b].module);
            const SdkCatalogEntry *e = sdk_catalog_module(modules[b].module, NULL);
            for (size_t i = 0; i < modules[b].count; ++i) {
                CHECK((sdk_catalog_find(modules[a].module, e[i].name) == &e[i]) == sees);
            }
        }
    }
}

static FILE *create(const char *dir, const char *name) {
    char path[1024];
    int len = snprintf(path, sizeof(path), "%s/%s", dir, name);
    CHECK(len > 0 && (size_t)len < sizeof(path));
    FILE *f = fopen(path, "w");
    CHECK(f);
    return f;
}

/* Imports are per file, so each file holds one import set and same-named types
 * of different modules cannot collide. Every row is its own function. Without
 * main_swift, emit the device functions, numbered by catalog index. */
static void emit_rows(const char *dir, FILE *main_swift, int *file, const char *module,
                      const SdkCatalogEntry *e, size_t n) {
    enum { ROWS_PER_FILE = 100 };
    static int id;
    for (size_t first = 0; first < n; ++first) {
        size_t before = 0;
        while (before < first && strcmp(e[before].imports, e[first].imports)) ++before;
        if (before < first) continue;
        FILE *f = NULL;
        int rows = 0;
        for (size_t i = first; i < n; ++i) {
            if (strcmp(e[i].imports, e[first].imports)) continue;
            if (!f) {
                char name[64];
                snprintf(name, sizeof(name), "Types%d.swift", (*file)++);
                f = create(dir, name);
                fprintf(f, "import %s\n", module);
                for (const char *p = e[i].imports; *p; p += strspn(p, ",")) {
                    size_t len = strcspn(p, ",");
                    fprintf(f, "import %.*s\n", (int)len, p);
                    p += len;
                }
            }
            if (main_swift) {
                fprintf(f, "func t%d() { typealias T = %s; check(T.self, \"%s.%s\", \"%s\", "
                           "%u, %u, %u, %u, %s, %s, (MemoryLayout<T>.size, MemoryLayout<T>.stride, "
                           "MemoryLayout<T>.alignment, MemoryLayout<T?>.size)) }\n",
                        id, e[i].name, module, e[i].name, e[i].mangled, e[i].size, e[i].stride,
                        e[i].alignment, e[i].extra_inhabitants, e[i].is_pod ? "true" : "false",
                        e[i].is_reference ? "true" : "false");
                fprintf(main_swift, "t%d()\n", id++);
            } else {
                size_t index = (size_t)(&e[i] - sdk_catalog_at(0));
                fprintf(f, "@_silgen_name(\"layout_%zu\") public func layout_%zu() -> Int { "
                           "typealias T = %s; return MemoryLayout<T>.size | MemoryLayout<T>.stride << 24 "
                           "| MemoryLayout<T>.alignment << 48 }\n", index, index, e[i].name);
            }
            if (++rows == ROWS_PER_FILE) {
                CHECK(!ferror(f) && !fclose(f));
                f = NULL;
                rows = 0;
            }
        }
        if (f) CHECK(!ferror(f) && !fclose(f));
    }
}

static void emit_device(const char *dir) {
    int file = 0;
    for (size_t i = 0; i < MODULE_COUNT; ++i) {
        const char *module = modules[i].module;
        emit_rows(dir, NULL, &file, module, sdk_catalog_module(module, NULL), modules[i].count);
    }
}

/* Returns the number of comparisons in the probe. */
static size_t emit_runtime(const char *dir) {
    size_t total = 0;
    int file = 0;
    FILE *f = create(dir, "Runtime.swift");
    CHECK(fputs(runtime_swift, f) >= 0 && !fclose(f));
    f = create(dir, "main.swift");
    fputs("import Foundation\ndisableDisplays()\n", f);
    for (size_t a = 0; a < MODULE_COUNT; ++a) {
        for (size_t b = 0; b < MODULE_COUNT; ++b) {
            const char *importer = modules[a].module, *module = modules[b].module;
            if (a != b && !is_visible(importer, module)) continue;
            emit_rows(dir, f, &file, importer, sdk_catalog_module(module, NULL), modules[b].count);
            total += modules[b].count;
        }
    }
    fprintf(f, "let expected = tamper == 0 ? 0 : %zu\n"
               "print(\"column \\(tamper): \\(checked) comparisons, \\(different) differences\")\n"
               "exit(checked == %zu && different == expected ? 0 : 1)\n", total, total);
    CHECK(!ferror(f) && !fclose(f));
    return total;
}

static void run(const char *command) {
    fflush(stdout);
    if (system(command)) {
        fprintf(stderr, "failed: %s\n", command);
        exit(1);
    }
}

static char temp[1024];

static void clean_up(void) {
    char command[sizeof(temp) + 16];
    snprintf(command, sizeof(command), "rm -rf '%s'", temp);
    if (chdir("/") || system(command)) fprintf(stderr, "could not remove %s\n", temp);
}

/* The optimizer returns a constant exactly when the layout is fixed. */
static void test_device(void) {
    CHECK(!mkdir("device", 0700));
    emit_device("device");
    run("timeout 300 xcrun --sdk iphoneos" SDK_CATALOG_IOS_VERSION " swiftc -O -wmo -emit-ir "
        "-target arm64-apple-ios" SDK_CATALOG_IOS_VERSION " -swift-version 5 -suppress-warnings "
        "-module-name Device device/*.swift -o device.ll");
    FILE *f = fopen("device.ll", "r");
    CHECK(f);
    char *line = NULL;
    size_t cap = 0, seen = 0, fixed = 0, different = 0;
    while (getline(&line, &cap, f) > 0) {
        const char *at = strncmp(line, "define ", 7) ? NULL : strstr(line, "@layout_");
        if (!at) continue;
        char *end = NULL;
        size_t index = strtoul(at + 8, &end, 10);
        if (*end != '(') continue; /* a helper shared by merged functions */
        const SdkCatalogEntry *e = sdk_catalog_at(index);
        CHECK(e && getline(&line, &cap, f) > 0);
        if (!strcmp(line, "entry:\n")) CHECK(getline(&line, &cap, f) > 0);
        unsigned long long value = 0;
        bool constant = sscanf(line, " ret i64 %llu", &value) == 1;
        unsigned long long expected = e->size | (unsigned long long)e->stride << 24
                                    | (unsigned long long)e->alignment << 48;
        if (constant != e->is_fixed_layout || (constant && value != expected)) {
            printf("DIFF %s.%s: device compiler says %s", e->module, e->name, line);
            ++different;
        }
        ++seen;
        fixed += constant;
    }
    free(line);
    CHECK(!ferror(f) && !fclose(f));
    printf("device: %zu types, %zu fixed layouts, %zu differences\n", seen, fixed, different);
    CHECK(seen == sdk_catalog_count() && !different);
}

static void test_runtime(void) {
    CHECK(!mkdir("runtime", 0700) && emit_runtime("runtime") && !chdir("runtime"));
    run("timeout 300 xcrun --sdk iphonesimulator" SDK_CATALOG_IOS_VERSION " swiftc "
        "-target arm64-apple-ios" SDK_CATALOG_IOS_VERSION "-simulator -swift-version 5 -Onone "
        "-j4 -suppress-warnings -module-name Probe *.swift -o probe");
    /* The runtime loads without a device when these variables name its root. */
    run("xcrun simctl list runtimes -j | python3 -c 'import json, sys\n"
        "print(next(r[\"runtimeRoot\"] for r in json.load(sys.stdin)[\"runtimes\"]\n"
        "    if r.get(\"platform\") == \"iOS\" and r[\"version\"] == \"" SDK_CATALOG_IOS_VERSION "\"\n"
        "    and r[\"isAvailable\"]))' > root");
    for (int column = 0; column <= 7; ++column) {
        char command[1024];
        snprintf(command, sizeof(command),
                 "R=$(cat root) && timeout 5 /usr/bin/env -i PATH=/usr/bin:/bin HOME=\"$PWD\" "
                 "CFFIXED_USER_HOME=\"$PWD\" TMPDIR=\"$PWD\" DYLD_ROOT_PATH=\"$R\" "
                 "SIMULATOR_ROOT=\"$R\" IPHONE_SIMULATOR_ROOT=\"$R\" "
                 "SIMULATOR_SHARED_RESOURCES_DIRECTORY=\"$PWD\" "
                 "IPHONE_SHARED_RESOURCES_DIRECTORY=\"$PWD\" ./probe %d", column);
        run(command);
    }
    CHECK(!chdir(".."));
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    bool emit = argc == 3 && !strcmp(mode, "--emit");
    bool unit = !strcmp(mode, "--unit"), device = !strcmp(mode, "--device");
    bool runtime = !strcmp(mode, "--runtime");
    CHECK(argc == 1 || emit || (argc == 2 && (unit || device || runtime)));
    test_table();
    test_lookup();
    printf("%zu entries, lookup tests passed\n", sdk_catalog_count());
    if (unit) return 0;
    if (emit) {
        CHECK(!chdir(argv[2]) && !mkdir("device", 0700) && !mkdir("runtime", 0700));
        emit_device("device");
        printf("emitted %zu comparisons\n", emit_runtime("runtime"));
        return 0;
    }
    const char *base = getenv("TMPDIR");
    int len = snprintf(temp, sizeof(temp), "%s/sdk_catalog.XXXXXX", base && *base ? base : "/tmp");
    CHECK(len > 0 && (size_t)len < sizeof(temp) && !strchr(temp, '\''));
    CHECK(mkdtemp(temp) && !atexit(clean_up) && !chdir(temp));
    if (!runtime) test_device();
    if (!device) test_runtime();
    puts("sdk catalog differential tests passed");
    return 0;
}
