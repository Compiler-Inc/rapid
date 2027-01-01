/* Build with sdk/sdk_conformances.c on an arm64 host that has the iOS 27.3 SDK
 * and simulator runtime. With no arguments, run everything:
 * --unit       check the lookup API and table invariants (always runs)
 * --bits       ask the compiler about every type and protocol
 * --imports    check that every spelling needs exactly the imports it lists
 * --device     check how device code references every conformance, link every
 *              exported symbol against the device SDK, and demangle all of them
 * --versions   check since which iOS version each symbol can be referenced
 * --runtime    compare every conformance with the iOS 27.3 simulator runtime
 * --emit DIR   write all generated sources into an existing directory */
#define _DARWIN_C_SOURCE
#include "../sdk/sdk_conformances.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #c); exit(1); \
} } while (0)

#define IOS SDK_CONFORMANCES_IOS_VERSION
#define SWIFTC_FOR(version) "timeout 300 xcrun --sdk iphoneos" IOS " swiftc -target arm64-apple-ios" version " "
#define DEVICE_SWIFTC SWIFTC_FOR(IOS)
#define SIMULATOR_SWIFTC "timeout 300 xcrun --sdk iphonesimulator" IOS " swiftc -target arm64-apple-ios" \
    IOS "-simulator "

/* FNV-1a over module, name, mangling and imports of every row. The compiler can
 * check all of these but not which of several valid spellings or modules a row
 * should use, so deliberate changes must update this. */
static const uint64_t spelling = 0xd7f3ae1b7a8df70d;

/* Losing a row changes these counts. */
static const struct { const char *module; size_t count; } modules[] = {
    {"AVFAudio", 58},
    {"AVFoundation", 242},
    {"ActivityKit", 13},
    {"Combine", 229},
    {"CoreData", 95},
    {"CoreFoundation", 130},
    {"CoreGraphics", 79},
    {"CoreImage", 39},
    {"CoreLocation", 51},
    {"CoreMedia", 12},
    {"CoreText", 168},
    {"CoreTransferable", 8},
    {"CryptoKit", 120},
    {"Dispatch", 45},
    {"Foundation", 810},
    {"MapKit", 151},
    {"OSLog", 16},
    {"ObjectiveC", 13},
    {"Observation", 11},
    {"QuartzCore", 54},
    {"RegexBuilder", 16},
    {"Security", 16},
    {"StoreKit", 131},
    {"Swift", 493},
    {"SwiftUI", 998},
    {"Symbols", 17},
    {"Synchronization", 10},
    {"System", 29},
    {"UIKit", 1120},
    {"UniformTypeIdentifiers", 3},
    {"UserNotifications", 33},
    {"WebKit", 117},
    {"WidgetKit", 40},
    {"os", 25},
    {"os_workgroup", 2},
};
enum { MODULE_COUNT = sizeof(modules) / sizeof(modules[0]) };

/* Conforming types per protocol, and pairs of type and protocol that own a symbol. */
static const size_t conforming[SDK_PROTOCOL_COUNT] = {3326, 2922, 87, 396, 396, 3536, 19, 47, 1466, 1079, 28};
enum { PAIR_COUNT = 9766 };

static bool conforms(const SdkConformanceEntry *e, unsigned protocol) {
    return e->conforms & SDK_CONFORMS(protocol);
}

static void test_table(void) {
    size_t n = sdk_conformances_count(), grouped = 0, pairs = 0;
    size_t totals[SDK_PROTOCOL_COUNT] = {0};
    uint64_t hash = 0xcbf29ce484222325;
    CHECK(!strcmp(SDK_CONFORMANCES_SWIFT_VERSION, "6.4.4"));
    CHECK(!sdk_conformances_at(n) && !sdk_conformances_at(SIZE_MAX));
    for (size_t i = 0; i < n; ++i) {
        const SdkConformanceEntry *e = sdk_conformances_at(i);
        CHECK(e && *e->module && *e->name && *e->mangled && e->imports);
        CHECK(sdk_conformances_find(e->module, e->name) == e);
        CHECK(sdk_conformances_find_mangled(e->mangled) == e);
        char symbol[512];
        int len = snprintf(symbol, sizeof(symbol), "$s%s", e->mangled);
        CHECK(len > 0 && (size_t)len < sizeof(symbol) && sdk_conformances_find_mangled(symbol) == e);
        symbol[len - 1] = '\0';
        CHECK(sdk_conformances_find_mangled(symbol) != e);
        const char *const columns[] = {e->module, e->name, e->mangled, e->imports};
        for (size_t c = 0; c < sizeof(columns) / sizeof(columns[0]); ++c) {
            const char *p = columns[c];
            do hash = (hash ^ (unsigned char)*p) * 0x100000001b3; while (*p++);
        }
        const SdkConformanceEntry *prev = i ? sdk_conformances_at(i - 1) : NULL;
        int order = prev ? strcmp(prev->module, e->module) : -1;
        CHECK(order < 0 || (!order && strcmp(prev->name, e->name) < 0));

        CHECK(!(e->conforms >> SDK_PROTOCOL_COUNT));
        CHECK(conforms(e, SDK_EQUATABLE) || !(conforms(e, SDK_HASHABLE) || conforms(e, SDK_COMPARABLE)));
        CHECK(conforms(e, SDK_SENDABLE) || !conforms(e, SDK_ERROR));
        for (unsigned p = 0; p < SDK_PROTOCOL_COUNT; ++p) {
            const SdkConformance *c = sdk_conformances_get(e, (SdkProtocol)p);
            totals[p] += conforms(e, p);
            CHECK(!c == (!conforms(e, p) || p == SDK_SENDABLE));
            if (!c) continue;
            ++pairs;
            size_t end = strlen(c->descriptor);
            CHECK(!strncmp(c->descriptor, "$s", 2) && !strcmp(c->descriptor + end - 2, "Mc"));
            bool direct = c->access == SDK_WITNESS_DIRECT, local = c->access == SDK_WITNESS_LOCAL;
            CHECK(direct || local || c->access == SDK_WITNESS_RUNTIME);
            CHECK(!*c->provider == local && !c->introduced == local && !c->witness_table == !direct);
            if (direct) {
                CHECK(!strncmp(c->witness_table, c->descriptor, end - 2));
                CHECK(!strcmp(c->witness_table + end - 2, "WP"));
            }
        }
    }
    CHECK(hash == spelling);
    CHECK(pairs == PAIR_COUNT && !memcmp(totals, conforming, sizeof(totals)));
    for (size_t i = 0; i < MODULE_COUNT; ++i) {
        size_t count = 0;
        const SdkConformanceEntry *e = sdk_conformances_module(modules[i].module, &count);
        CHECK(e && e == sdk_conformances_at(grouped) && count == modules[i].count);
        CHECK(sdk_conformances_module(modules[i].module, NULL) == e);
        grouped += count;
    }
    CHECK(grouped == n);
}

static void test_lookup(void) {
    size_t count = 1;
    CHECK(!sdk_conformances_module("UIKi", &count) && !count);
    count = 1;
    CHECK(!sdk_conformances_module(NULL, &count) && !count);
    CHECK(!sdk_conformances_module("", NULL) && !sdk_conformances_module("zzz", NULL));
    CHECK(!sdk_conformances_find(NULL, "UIView") && !sdk_conformances_find("UIKit", NULL));
    CHECK(!sdk_conformances_find("UIKit", "") && !sdk_conformances_find("", "UIView"));
    CHECK(!sdk_conformances_find("UIKit", "uiview") && !sdk_conformances_find("UIKit", "UIViewX"));
    CHECK(!sdk_conformances_find("UIKit", "CGRect") && !sdk_conformances_find("zzz", "UIView"));
    CHECK(!sdk_conformances_find_mangled(NULL) && !sdk_conformances_find_mangled(""));
    CHECK(!sdk_conformances_find_mangled("$s") && !sdk_conformances_find_mangled("$s$sSo6UIViewC"));

    const SdkConformanceEntry *number = sdk_conformances_find("Swift", "Int");
    CHECK(number && (number->conforms & SDK_CONFORMS_CODABLE) == SDK_CONFORMS_CODABLE);
    const SdkConformance *c = sdk_conformances_get(number, SDK_EQUATABLE);
    CHECK(c && c->access == SDK_WITNESS_DIRECT && !strcmp(c->witness_table, "$sSiSQsWP"));
    CHECK(!strcmp(c->descriptor, "$sSiSQsMc") && !strcmp(c->provider, "Swift"));
    CHECK(conforms(number, SDK_SENDABLE) && !sdk_conformances_get(number, SDK_SENDABLE));
    CHECK(!sdk_conformances_get(number, SDK_PROTOCOL_COUNT) && !sdk_conformances_get(number, (SdkProtocol)-1));
    CHECK(!sdk_conformances_get(number, SDK_ERROR) && !sdk_conformances_get(NULL, SDK_EQUATABLE));
    c = sdk_conformances_get(sdk_conformances_find_mangled("$sSo6CGRectV"), SDK_ENCODABLE);
    CHECK(c && c->access == SDK_WITNESS_RUNTIME && !c->witness_table);
    CHECK(!strcmp(c->descriptor, "$sSo6CGRectVSE12CoreGraphicsMc") && !strcmp(c->provider, "CoreGraphics"));
    c = sdk_conformances_get(sdk_conformances_find("UIKit", "UIView"), SDK_HASHABLE);
    CHECK(c && c == sdk_conformances_get(sdk_conformances_find("ObjectiveC", "NSObject"), SDK_HASHABLE));
    CHECK(!strcmp(c->descriptor, "$sSo8NSObjectCSH10ObjectiveCMc"));
    c = sdk_conformances_get(sdk_conformances_find("UIKit", "UIView.ContentMode"), SDK_RAW_REPRESENTABLE);
    CHECK(c && c->access == SDK_WITNESS_LOCAL && !strcmp(c->descriptor, "$sSo17UIViewContentModeVSYSCMc"));

    c = sdk_conformances_get(sdk_conformances_find("CoreFoundation", "CGFloat"), SDK_EQUATABLE);
    CHECK(c && !strcmp(c->provider, "CoreFoundation") && !strcmp(c->descriptor, "$s12CoreGraphics7CGFloatVSQAAMc"));
    CHECK(c->introduced == 1300);
    c = sdk_conformances_get(sdk_conformances_find("Foundation", "UUID"), SDK_COMPARABLE);
    CHECK(c && c->introduced == 1700); /* newer than UUID itself */
    CHECK(!conforms(sdk_conformances_find("SwiftUI", "DragGesture"), SDK_SENDABLE));
    CHECK(conforms(sdk_conformances_find("Synchronization", "Mutex<Int>"), SDK_SENDABLE));

    for (unsigned p = 0; p < SDK_PROTOCOL_COUNT; ++p) {
        char name[64];
        snprintf(name, sizeof(name), "Swift.%s", sdk_protocol_name((SdkProtocol)p));
        CHECK(sdk_protocol_bits(name) == SDK_CONFORMS(p) && sdk_protocol_bits(name + 6) == SDK_CONFORMS(p));
        CHECK(!sdk_protocol_descriptor((SdkProtocol)p) == (p == SDK_SENDABLE));
    }
    CHECK(sdk_protocol_bits("Codable") == SDK_CONFORMS_CODABLE);
    CHECK(sdk_protocol_bits("Swift.Codable") == SDK_CONFORMS_CODABLE);
    CHECK(!sdk_protocol_bits(NULL) && !sdk_protocol_bits("") && !sdk_protocol_bits("Swift."));
    CHECK(!sdk_protocol_bits("equatable") && !sdk_protocol_bits("Swift.Swift.Error"));
    CHECK(!sdk_protocol_name(SDK_PROTOCOL_COUNT) && !sdk_protocol_descriptor(SDK_PROTOCOL_COUNT));
    CHECK(!sdk_protocol_name((SdkProtocol)-1) && !sdk_protocol_descriptor((SdkProtocol)-1));
}

static FILE *create(const char *path) {
    FILE *f = fopen(path, "w");
    CHECK(f);
    return f;
}

static void finish(FILE *f) {
    CHECK(!ferror(f) && !fclose(f));
}

/* Imports are per file, so rows that need the same imports share one file. */
static struct { size_t first, count; } sets[256];
static size_t set_count;

static bool in_set(size_t set, size_t index) {
    const SdkConformanceEntry *a = sdk_conformances_at(sets[set].first), *b = sdk_conformances_at(index);
    return !strcmp(a->module, b->module) && !strcmp(a->imports, b->imports);
}

static void find_sets(void) {
    set_count = 0;
    for (size_t i = 0; i < sdk_conformances_count(); ++i) {
        size_t s = 0;
        while (s < set_count && !in_set(s, i)) ++s;
        if (s == set_count) {
            CHECK(set_count < sizeof(sets) / sizeof(sets[0]));
            sets[set_count].first = i;
            sets[set_count++].count = 0;
        }
        ++sets[s].count;
    }
}

/* Every import is on the first line. Leaves out one listed import if `without`
 * is its index. */
static FILE *create_set(const char *path, size_t set, size_t without) {
    FILE *f = create(path);
    const SdkConformanceEntry *e = sdk_conformances_at(sets[set].first);
    fprintf(f, "import %s", e->module);
    size_t index = 0;
    for (const char *p = e->imports; *p; p += strspn(p, ",")) {
        size_t len = strcspn(p, ",");
        if (index++ != without) fprintf(f, "; import %.*s", (int)len, p);
        p += len;
    }
    return f;
}

static FILE *create_full_set(const char *dir, size_t set) {
    char path[64];
    snprintf(path, sizeof(path), "%s/s%zu.swift", dir, set);
    FILE *f = create_set(path, set, SIZE_MAX);
    fputs("; import Foundation; import CoreGraphics\n", f);
    return f;
}

static size_t import_count(size_t set) {
    const char *p = sdk_conformances_at(sets[set].first)->imports;
    size_t count = *p != '\0';
    for (; *p; ++p) count += *p == ',';
    return count;
}

/* These protocols also apply to types that cannot be copied or escape. */
static const char *suppressed(unsigned protocol) {
    bool any = protocol == SDK_EQUATABLE || protocol == SDK_HASHABLE || protocol == SDK_COMPARABLE
            || protocol == SDK_SENDABLE;
    return any ? " & ~Copyable & ~Escapable" : "";
}

static void emit_requirements(FILE *f) {
    fputs("#if !compiler(>=6.4.4) || compiler(>=6.4.5)\n"
          "#error(\"the catalog describes Swift 6.4.4\")\n#endif\n", f);
    for (unsigned p = 0; p < SDK_PROTOCOL_COUNT; ++p) {
        fprintf(f, "@inline(never) func require%u<T: %s%s>(_: T.Type) {}\n", p,
                sdk_protocol_name((SdkProtocol)p), suppressed(p));
    }
}

/* One line per type and protocol, starting at line 2. Overload resolution picks
 * the answer, and using it as a Never makes the compiler print it. Unlike a
 * failed requirement, which swiftc does not always report, the answer is always
 * there, so a line without one is a failure too. */
static void emit_bits(void) {
    CHECK(!mkdir("bits", 0700));
    FILE *f = create("bits/Answers.swift");
    fputs("struct Present {}\nstruct Absent {}\n", f);
    for (unsigned p = 0; p < SDK_PROTOCOL_COUNT; ++p) {
        fprintf(f, "func ask%u<T: ~Copyable & ~Escapable>(_: T.Type) -> Absent { Absent() }\n"
                   "func ask%u<T: %s%s>(_: T.Type) -> Present { Present() }\n", p, p,
                sdk_protocol_name((SdkProtocol)p), suppressed(p));
    }
    finish(f);
    for (size_t s = 0; s < set_count; ++s) {
        f = create_full_set("bits", s);
        for (size_t i = sets[s].first; i < sdk_conformances_count(); ++i) {
            if (!in_set(s, i)) continue;
            for (unsigned p = 0; p < SDK_PROTOCOL_COUNT; ++p) {
                fprintf(f, "func t%zu_%u() { let x = ask%u(%s.self); let _: Never = x }\n", i, p, p,
                        sdk_conformances_at(i)->name);
            }
        }
        finish(f);
    }
}

/* One line per type, starting at line 2. sN.swift has the listed imports only
 * and sN_K.swift all of them except the Kth. */
static void emit_imports(void) {
    CHECK(!mkdir("imports", 0700));
    FILE *f = create("imports/Named.swift");
    fputs("enum Named<T: ~Copyable & ~Escapable> {}\n", f);
    finish(f);
    for (size_t s = 0; s < set_count; ++s) {
        for (size_t k = 0; k <= import_count(s); ++k) {
            char path[64];
            if (k < import_count(s)) snprintf(path, sizeof(path), "imports/s%zu_%zu.swift", s, k);
            else snprintf(path, sizeof(path), "imports/s%zu.swift", s);
            f = create_set(path, s, k);
            fputs("\n", f);
            for (size_t i = sets[s].first; i < sdk_conformances_count(); ++i) {
                if (in_set(s, i)) fprintf(f, "func t%zu(_: Named<%s>.Type) {}\n", i, sdk_conformances_at(i)->name);
            }
            finish(f);
        }
    }
}

/* Calls visit for every type and protocol that own a symbol, in table order. */
static void each_pair(void (*visit)(FILE *, size_t, const SdkConformance *, unsigned), FILE *f) {
    size_t pair = 0;
    for (size_t i = 0; i < sdk_conformances_count(); ++i) {
        for (unsigned p = 0; p < SDK_PROTOCOL_COUNT; ++p) {
            const SdkConformance *c = sdk_conformances_get(sdk_conformances_at(i), (SdkProtocol)p);
            if (c) visit(f, pair++, c, p);
        }
    }
}

static void emit_declaration(FILE *f, size_t pair, const SdkConformance *c, unsigned protocol) {
    (void)protocol;
    if (c->access == SDK_WITNESS_LOCAL) return;
    fprintf(f, "extern const char d%zu __asm__(\"_%s\");\n", pair, c->descriptor);
    if (c->witness_table) fprintf(f, "extern const char w%zu __asm__(\"_%s\");\n", pair, c->witness_table);
}

static void emit_addresses(FILE *f, size_t pair, const SdkConformance *c, unsigned protocol) {
    (void)protocol;
    if (c->access == SDK_WITNESS_LOCAL) fprintf(f, "    {\"_%s\", 0, 0},\n", c->descriptor);
    else if (!c->witness_table) fprintf(f, "    {0, &d%zu, 0},\n", pair);
    else fprintf(f, "    {0, &d%zu, &w%zu},\n", pair, pair);
}

/* A strong reference to each exported symbol: linking fails if one is missing. */
static void emit_symbols(const char *path) {
    FILE *f = create(path);
    each_pair(emit_declaration, f);
    for (unsigned p = 0; p < SDK_PROTOCOL_COUNT; ++p) {
        const char *symbol = sdk_protocol_descriptor((SdkProtocol)p);
        if (symbol) fprintf(f, "extern const char p%u __asm__(\"_%s\");\n", p, symbol);
    }
    fputs("static const struct { const char *local; const void *descriptor, *table; } pairs[] = {\n", f);
    each_pair(emit_addresses, f);
    fputs("};\nstatic const void *const protocols[] = {", f);
    for (unsigned p = 0; p < SDK_PROTOCOL_COUNT; ++p) {
        if (sdk_protocol_descriptor((SdkProtocol)p)) fprintf(f, "&p%u, ", p);
        else fputs("0, ", f);
    }
    fputs("};\n"
          "const char *pair_local(long i) { return pairs[i].local; }\n"
          "const void *pair_descriptor(long i) { return pairs[i].descriptor; }\n"
          "const void *pair_table(long i) { return pairs[i].table; }\n"
          "const void *protocol_descriptor(long i) { return protocols[i]; }\n", f);
    finish(f);
}

/* Generic calls make the compiler produce each witness table its own way. */
static void emit_device(void) {
    if (!access("device", F_OK)) return;
    CHECK(!mkdir("device", 0700));
    FILE *f = create("device/Requirements.swift");
    emit_requirements(f);
    finish(f);
    emit_symbols("device/symbols.c");
    for (size_t s = 0; s < set_count; ++s) {
        f = create_full_set("device", s);
        for (size_t i = sets[s].first; i < sdk_conformances_count(); ++i) {
            const SdkConformanceEntry *e = sdk_conformances_at(i);
            if (!in_set(s, i)) continue;
            fprintf(f, "public func t%zu() { typealias T = %s", i, e->name);
            for (unsigned p = 0; p < SDK_PROTOCOL_COUNT; ++p) {
                if (conforms(e, p) && p != SDK_SENDABLE) fprintf(f, "; require%u(T.self)", p);
            }
            fputs(" }\n", f);
        }
        finish(f);
    }
}

/* `any P.Type` holds the metadata and the witness table that the compiler
 * chose. A witness table starts with a pointer to its conformance descriptor.
 * Only present conformances are looked up: the runtime also finds those that
 * frameworks keep internal, which no client can use. --bits covers absence. */
static const char runtime_swift[] =
    "#if !compiler(>=6.4.4) || compiler(>=6.4.5)\n"
    "#error(\"the catalog describes Swift 6.4.4\")\n"
    "#endif\n"
    "import Foundation\n"
    "\n"
    "typealias Pointer = UnsafeRawPointer\n"
    "@_silgen_name(\"pair_local\") func pairLocal(_ i: Int) -> UnsafePointer<CChar>?\n"
    "@_silgen_name(\"pair_descriptor\") func pairDescriptor(_ i: Int) -> Pointer?\n"
    "@_silgen_name(\"pair_table\") func pairTable(_ i: Int) -> Pointer?\n"
    "@_silgen_name(\"protocol_descriptor\") func protocolDescriptor(_ i: Int) -> Pointer?\n"
    "@_silgen_name(\"swift_conformsToProtocol\") func lookUp(_ type: Pointer, _ protocol: Pointer) -> Pointer?\n"
    "\n"
    "var types = 0, pairs = 0, different = 0\n"
    "func fail(_ message: String) { different += 1; print(\"DIFF\", message) }\n"
    "\n"
    "func type(_ type: any (~Copyable & ~Escapable).Type, _ name: String, _ mangled: String) {\n"
    "    types += 1\n"
    "    let symbol = _mangledTypeName(unsafeBitCast(type, to: Any.Type.self)) ?? \"\"\n"
    "    if symbol != mangled { fail(\"\\(name) mangled \\(symbol)\") }\n"
    "}\n"
    "\n"
    "func pair<P>(_ existential: P, _ i: Int, _ p: Int, _ name: String) {\n"
    "    pairs += 1\n"
    "    let (metadata, table) = unsafeBitCast(existential, to: (Pointer, Pointer).self)\n"
    "    let descriptor = table.load(as: Pointer.self)\n"
    "    let found = lookUp(metadata, protocolDescriptor(p)!)\n"
    "    if let local = pairLocal(i) {\n"
    "        var info = Dl_info(), own = Dl_info()\n"
    "        /* Frameworks carry copies of these, and any copy may be found first. */\n"
    "        if found == nil { fail(\"\\(name) runtime lookup\") }\n"
    "        let known = dladdr(descriptor, &info) != 0 && dladdr(protocolTable, &own) != 0\n"
    "        let symbol = info.dli_sname.map { \"_\" + String(cString: $0) } ?? \"\"\n"
    "        if !known || info.dli_fbase != own.dli_fbase || info.dli_saddr != UnsafeMutableRawPointer(mutating: descriptor)\n"
    "            || symbol != String(cString: local) { fail(\"\\(name) local descriptor \\(symbol)\") }\n"
    "    } else {\n"
    "        if found?.load(as: Pointer.self) != descriptor { fail(\"\\(name) runtime lookup\") }\n"
    "        if descriptor != pairDescriptor(i) { fail(\"\\(name) descriptor\") }\n"
    "        if let expected = pairTable(i), expected != table { fail(\"\\(name) witness table\") }\n"
    "    }\n"
    "}\n"
    "\n"
    "/* Any address inside this executable. */\n"
    "let protocolTable = unsafeBitCast(pairLocal as @convention(thin) (Int) -> UnsafePointer<CChar>?, to: Pointer.self)\n"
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

static void emit_runtime(void) {
    CHECK(!mkdir("runtime", 0700));
    emit_symbols("runtime/symbols.c");
    FILE *f = create("runtime/Runtime.swift");
    CHECK(fputs(runtime_swift, f) >= 0);
    finish(f);
    size_t n = sdk_conformances_count(), pair = 0;
    size_t *first = calloc(n, sizeof(*first));
    CHECK(first);
    for (size_t i = 0; i < n; ++i) {
        first[i] = pair;
        for (unsigned p = 0; p < SDK_PROTOCOL_COUNT; ++p) {
            pair += sdk_conformances_get(sdk_conformances_at(i), (SdkProtocol)p) != NULL;
        }
    }
    for (size_t s = 0; s < set_count; ++s) {
        f = create_full_set("runtime", s);
        for (size_t i = sets[s].first; i < n; ++i) {
            const SdkConformanceEntry *e = sdk_conformances_at(i);
            if (!in_set(s, i)) continue;
            fprintf(f, "func t%zu() { typealias T = %s; type(T.self as any (~Copyable & ~Escapable).Type, \"%s.%s\", \"%s\")", i, e->name,
                    e->module, e->name, e->mangled);
            size_t next = first[i];
            for (unsigned p = 0; p < SDK_PROTOCOL_COUNT; ++p) {
                if (!conforms(e, p) || p == SDK_SENDABLE) continue;
                const char *protocol = sdk_protocol_name((SdkProtocol)p);
                fprintf(f, "; pair(T.self as any (%s%s).Type, %zu, %u, \"%s.%s: %s\")", protocol,
                        suppressed(p), next++, p, e->module, e->name, protocol);
            }
            fputs(" }\n", f);
        }
        finish(f);
    }
    free(first);
    f = create("runtime/main.swift");
    fputs("import Foundation\ndisableDisplays()\n", f);
    for (size_t i = 0; i < n; ++i) fprintf(f, "t%zu()\n", i);
    fprintf(f, "print(\"runtime: \\(types) types, \\(pairs) witness tables, "
               "\\(different) differences\")\n"
               "exit(types == %zu && pairs == %zu && different == 0 ? 0 : 1)\n", n, pair);
    finish(f);
}

static void run(const char *command) {
    fflush(stdout);
    if (system(command)) {
        fprintf(stderr, "failed: %s\n", command);
        exit(1);
    }
}

static char temp[PATH_MAX];

static void clean_up(void) {
    char command[sizeof(temp) + 16];
    snprintf(command, sizeof(command), "rm -rf '%s'", temp);
    if (chdir("/") || system(command)) fprintf(stderr, "could not remove %s\n", temp);
}

typedef enum Answer { NONE, OTHER, PRESENT, ABSENT } Answer;

/* What the compiler said about each line of dir/name.swift after the first. It
 * may say nothing about any other line, and must exit with 1 if it reported
 * errors and with 0 if not. */
static Answer *read_answers(const char *dir, const char *name, size_t lines) {
    char path[96], prefix[96], *line = NULL;
    size_t cap = 0;
    bool failed = false, complete = false;
    Answer *answers = calloc(lines, sizeof(*answers));
    snprintf(path, sizeof(path), "%s/%s.swift.log", dir, name);
    int len = snprintf(prefix, sizeof(prefix), "%s/%s.swift:", dir, name);
    FILE *f = fopen(path, "r");
    CHECK(answers && f && len > 0);
    while (getline(&line, &cap, f) > 0) {
        complete = !strcmp(line, failed ? "exit 1\n" : "exit 0\n");
        const char *message = strstr(line, "error: ");
        if (!message) continue;
        failed = true;
        size_t at = strncmp(line, prefix, (size_t)len) ? 0 : strtoul(line + len, NULL, 10);
        if (at < 2 || at - 2 >= lines) {
            fprintf(stderr, "unexpected error: %s", line);
            exit(1);
        }
        Answer a = OTHER;
        if (!strncmp(message, "error: cannot convert value of type 'Present'", 45)) a = PRESENT;
        if (!strncmp(message, "error: cannot convert value of type 'Absent'", 44)) a = ABSENT;
        answers[at - 2] = answers[at - 2] == NONE || answers[at - 2] == a ? a : OTHER;
    }
    CHECK(complete && !ferror(f) && !fclose(f));
    free(line);
    return answers;
}

/* Compiles every sN file of a directory with the file named common. Each is its
 * own program: a module can add conformances to all others. */
static void typecheck(const char *dir, const char *common) {
    char command[1024];
    int len = snprintf(command, sizeof(command),
        "ls %s | grep '^s.*swift$' | xargs -n 1 -P 4 sh -c '" DEVICE_SWIFTC "-swift-version 6 -typecheck "
        "-suppress-warnings -diagnostic-style llvm -no-color-diagnostics -module-name Check %s/%s %s/$1 "
        "> %s/$1.log 2>&1; echo \"exit $?\" >> %s/$1.log' sh", dir, dir, common, dir, dir, dir);
    CHECK(len > 0 && (size_t)len < sizeof(command));
    run(command);
}

static void test_bits(void) {
    emit_bits();
    typecheck("bits", "Answers.swift");
    size_t different = 0;
    for (size_t s = 0; s < set_count; ++s) {
        char name[32];
        snprintf(name, sizeof(name), "s%zu", s);
        Answer *answers = read_answers("bits", name, sets[s].count * SDK_PROTOCOL_COUNT), *a = answers;
        for (size_t i = sets[s].first; i < sdk_conformances_count(); ++i) {
            if (!in_set(s, i)) continue;
            const SdkConformanceEntry *e = sdk_conformances_at(i);
            for (unsigned p = 0; p < SDK_PROTOCOL_COUNT; ++p, ++a) {
                if (*a == (conforms(e, p) ? PRESENT : ABSENT)) continue;
                printf("DIFF %s.%s: %s is %s\n", e->module, e->name, sdk_protocol_name((SdkProtocol)p),
                       *a == PRESENT ? "present" : *a == ABSENT ? "absent" : "unknown");
                ++different;
            }
        }
        free(answers);
    }
    printf("bits: %zu types, %zu answers, %zu differences\n", sdk_conformances_count(),
           sdk_conformances_count() * SDK_PROTOCOL_COUNT, different);
    CHECK(!different);
}

static void test_imports(void) {
    emit_imports();
    typecheck("imports", "Named.swift");
    size_t different = 0, checked = 0;
    for (size_t s = 0; s < set_count; ++s) {
        for (size_t k = 0; k <= import_count(s); ++k) {
            char name[32];
            bool complete = k == import_count(s);
            if (complete) snprintf(name, sizeof(name), "s%zu", s);
            else snprintf(name, sizeof(name), "s%zu_%zu", s, k);
            Answer *answers = read_answers("imports", name, sets[s].count), *a = answers;
            for (size_t i = sets[s].first; i < sdk_conformances_count(); ++i) {
                if (!in_set(s, i)) continue;
                ++checked;
                if ((*a++ == NONE) == complete) continue;
                const SdkConformanceEntry *e = sdk_conformances_at(i);
                printf("DIFF %s.%s: %s import in \"%s\"\n", e->module, e->name,
                       complete ? "missing" : "needless", e->imports);
                ++different;
            }
            free(answers);
        }
    }
    printf("imports: %zu spellings, %zu differences\n", checked, different);
    CHECK(!different);
}

static int compare_lines(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

typedef struct Lines { char *text, **line; size_t count; } Lines;

static Lines read_lines(const char *path) {
    struct stat info;
    FILE *f = fopen(path, "r");
    CHECK(f && !fstat(fileno(f), &info) && info.st_size > 0);
    size_t size = (size_t)info.st_size;
    Lines l = {malloc(size + 1), NULL, 0};
    CHECK(l.text && fread(l.text, 1, size, f) == size && !fclose(f));
    l.text[size] = '\0';
    size_t max = 1;
    for (size_t i = 0; i < size; ++i) max += l.text[i] == '\n';
    l.line = malloc(max * sizeof(*l.line));
    CHECK(l.line);
    for (char *p = strtok(l.text, "\n"); p; p = strtok(NULL, "\n")) l.line[l.count++] = p;
    return l;
}

static void free_lines(Lines *l) {
    free(l->line);
    free(l->text);
}

static bool has_symbol(const Lines *l, const char *symbol) {
    char name[512], *key = name;
    int len = snprintf(name, sizeof(name), "_%s", symbol);
    CHECK(len > 0 && (size_t)len < sizeof(name));
    return bsearch(&key, l->line, l->count, sizeof(*l->line), compare_lines);
}

static Lines undefined, defined, demangled, imported;
static size_t symbol_differences;

static void emit_name(FILE *f, size_t pair, const SdkConformance *c, unsigned protocol) {
    (void)pair;
    (void)protocol;
    fprintf(f, "%s\n%s\n", c->descriptor, c->witness_table ? c->witness_table : c->descriptor);
}

/* The module that a library belongs to, as an import names it. */
static const char *library_module(const char *library) {
    static const struct { const char *library, *module; } renamed[] = {
        {"SwiftUICore", "SwiftUI"},
        {"UIKitCore", "UIKit"},
        {"libswiftCore", "Swift"},
        {"libswift_Concurrency", "Swift"},
        {"libswift_StringProcessing", "Swift"},
        {"libswift_DarwinFoundation1", "Darwin"},
    };
    for (size_t i = 0; i < sizeof(renamed) / sizeof(renamed[0]); ++i) {
        if (!strcmp(library, renamed[i].library)) return renamed[i].module;
    }
    return strncmp(library, "libswift", 8) ? library : library + 8;
}

/* The linker records the library of each symbol: "_symbol library". */
static bool provided_by(const char *symbol, const char *module) {
    char name[512];
    int len = snprintf(name, sizeof(name), "_%s ", symbol);
    CHECK(len > 0 && (size_t)len < sizeof(name));
    size_t lo = 0, hi = imported.count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = strncmp(imported.line[mid], name, (size_t)len);
        if (!c) return !strcmp(library_module(imported.line[mid] + len), module);
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return false;
}

static void check_pair(FILE *f, size_t pair, const SdkConformance *c, unsigned protocol) {
    (void)f;
    char table[512], suffix[256];
    size_t stem = strlen(c->descriptor) - 2;
    CHECK(stem + 3 < sizeof(table));
    memcpy(table, c->descriptor, stem);
    memcpy(table + stem, "WP", 3);
    bool direct = c->access == SDK_WITNESS_DIRECT, local = c->access == SDK_WITNESS_LOCAL;
    /* The rest of a demangled name is the module that first declared it. */
    snprintf(suffix, sizeof(suffix), " : Swift.%s in %s", sdk_protocol_name((SdkProtocol)protocol),
             local ? "__C_Synthesized" : "");
    const char *a = demangled.line[2 * pair], *b = demangled.line[2 * pair + 1];
    const char *kind = direct ? "protocol witness table for " : "protocol conformance descriptor for ";
    bool named = !strncmp(a, "protocol conformance descriptor for ", 36) && !strncmp(b, kind, strlen(kind))
              && strstr(a, suffix) && strstr(b, suffix);
    bool linked = has_symbol(&undefined, table) == direct
               && has_symbol(&defined, c->descriptor) == local
               && (direct || has_symbol(&undefined, c->descriptor) != local);
    bool provided = local || (provided_by(c->descriptor, c->provider)
                              && (!direct || provided_by(c->witness_table, c->provider)));
    if (named && linked && provided) return;
    printf("DIFF %s: %s\n", c->descriptor, !named ? a : !linked ? "referenced differently" : "wrong provider");
    ++symbol_differences;
}

static void test_device(void) {
    emit_device();
    FILE *f = create("device/names.txt");
    each_pair(emit_name, f);
    finish(f);
    run("xcrun swift-demangle < device/names.txt > device/demangled.txt & a=$!; "
        "xcrun --sdk iphoneos" IOS " clang -target arm64-apple-ios" IOS " -c device/symbols.c -o device/symbols.o & b=$!; "
        DEVICE_SWIFTC "-swift-version 6 -Onone -wmo -parse-as-library -suppress-warnings -module-name Device "
        "-c device/*.swift -o device/types.o; c=$?; wait $a && wait $b && test $c -eq 0");
    run(DEVICE_SWIFTC "-emit-library -module-name Device device/types.o device/symbols.o -o device/linked.dylib");
    run("nm -ju device/types.o > device/undefined.txt && nm -jU device/types.o > device/defined.txt && "
        "nm -mu device/linked.dylib | sed -n 's/^.* external \\([^ ]*\\) (from \\(.*\\))$/\\1 \\2/p' > device/imported.txt");
    imported = read_lines("device/imported.txt");
    undefined = read_lines("device/undefined.txt");
    defined = read_lines("device/defined.txt");
    demangled = read_lines("device/demangled.txt");
    CHECK(demangled.count == 2 * PAIR_COUNT);
    qsort(undefined.line, undefined.count, sizeof(*undefined.line), compare_lines);
    qsort(defined.line, defined.count, sizeof(*defined.line), compare_lines);
    qsort(imported.line, imported.count, sizeof(*imported.line), compare_lines);
    each_pair(check_pair, NULL);
    free_lines(&undefined);
    free_lines(&defined);
    free_lines(&demangled);
    free_lines(&imported);
    printf("device: %d conformances linked and demangled, %zu differences\n", PAIR_COUNT, symbol_differences);
    CHECK(!symbol_differences);
}

static unsigned target_version;

static void check_weak(FILE *f, size_t pair, const SdkConformance *c, unsigned protocol) {
    (void)f;
    (void)pair;
    (void)protocol;
    if (c->access == SDK_WITNESS_LOCAL) return;
    const char *symbol = c->access == SDK_WITNESS_DIRECT ? c->witness_table : c->descriptor;
    bool weak = has_symbol(&undefined, symbol);
    if (weak == (c->introduced > target_version)) return;
    printf("DIFF %s: %s for iOS %u.%u\n", symbol, weak ? "weak" : "strong", target_version / 100,
           target_version % 100);
    ++symbol_differences;
}

/* The compiler references a symbol weakly when the deployment target is older.
 * Every iOS release is a target, so each symbol is seen strong in its own
 * version and weak in the one right before. */
static void test_versions(void) {
    static const struct { unsigned major, last_minor; } releases[] = {
        {13, 7}, {14, 8}, {15, 8}, {16, 7}, {17, 7}, {18, 7}, {26, 6}, {27, 3},
    };
    unsigned versions[128];
    size_t count = 0;
    for (size_t r = 0; r < sizeof(releases) / sizeof(releases[0]); ++r) {
        for (unsigned minor = 0; minor <= releases[r].last_minor; ++minor) {
            CHECK(count < sizeof(versions) / sizeof(versions[0]));
            versions[count++] = releases[r].major * 100 + minor;
        }
    }
    char newest[16];
    snprintf(newest, sizeof(newest), "%u.%u", versions[count - 1] / 100, versions[count - 1] % 100);
    CHECK(!strcmp(newest, IOS));
    emit_device();
    FILE *f = create("versions.txt");
    for (size_t v = 0; v < count; ++v) fprintf(f, "%u.%u\n", versions[v] / 100, versions[v] % 100);
    finish(f);
    run("xargs -n 1 -P 4 sh -c '" SWIFTC_FOR("$1") "-swift-version 6 -Onone -wmo -parse-as-library -suppress-warnings "
        "-Xfrontend -disable-availability-checking -module-name Device -c device/*.swift -o types-$1.o && "
        "{ nm -mu types-$1.o | sed -n \"s/^.* weak external //p\"; echo end; } > weak-$1.txt && rm types-$1.o' sh "
        "< versions.txt");
    for (size_t v = 0; v < count; ++v) {
        char path[32];
        target_version = versions[v];
        snprintf(path, sizeof(path), "weak-%u.%u.txt", target_version / 100, target_version % 100);
        undefined = read_lines(path);
        qsort(undefined.line, undefined.count, sizeof(*undefined.line), compare_lines);
        each_pair(check_weak, NULL);
        free_lines(&undefined);
    }
    printf("versions: %d conformances for %zu targets, %zu differences\n", PAIR_COUNT, count,
           symbol_differences);
    CHECK(!symbol_differences);
}

static void test_runtime(void) {
    emit_runtime();
    run("xcrun --sdk iphonesimulator" IOS " clang -target arm64-apple-ios" IOS "-simulator "
        "-c runtime/symbols.c -o runtime/symbols.o && "
        SIMULATOR_SWIFTC "-swift-version 5 -Onone -j4 -suppress-warnings -module-name Probe "
        "runtime/*.swift runtime/symbols.o -o runtime/probe");
    /* The runtime loads without a device when these variables name its root. */
    run("R=$(xcrun simctl list runtimes -j | python3 -c 'import json, sys\n"
        "print(next(r[\"runtimeRoot\"] for r in json.load(sys.stdin)[\"runtimes\"]\n"
        "    if r.get(\"platform\") == \"iOS\" and r[\"version\"] == \"" IOS "\" and r[\"isAvailable\"]))') && "
        "cd runtime && timeout 5 /usr/bin/env -i PATH=/usr/bin:/bin HOME=\"$PWD\" CFFIXED_USER_HOME=\"$PWD\" "
        "TMPDIR=\"$PWD\" DYLD_ROOT_PATH=\"$R\" SIMULATOR_ROOT=\"$R\" IPHONE_SIMULATOR_ROOT=\"$R\" "
        "SIMULATOR_SHARED_RESOURCES_DIRECTORY=\"$PWD\" IPHONE_SHARED_RESOURCES_DIRECTORY=\"$PWD\" "
        "./probe > probe.txt; r=$?; cat probe.txt; exit $r");
    /* A probe that stopped early or never ran did not print its totals. */
    char totals[128];
    snprintf(totals, sizeof(totals), "runtime: %zu types, %d witness tables, 0 differences",
             sdk_conformances_count(), PAIR_COUNT);
    Lines output = read_lines("runtime/probe.txt");
    CHECK(output.count && !strcmp(output.line[output.count - 1], totals));
    free_lines(&output);
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    bool emit = argc == 3 && !strcmp(mode, "--emit"), unit = !strcmp(mode, "--unit");
    bool bits = !strcmp(mode, "--bits"), imports = !strcmp(mode, "--imports");
    bool device = !strcmp(mode, "--device"), versions = !strcmp(mode, "--versions");
    bool runtime = !strcmp(mode, "--runtime");
    CHECK(argc == 1 || emit || (argc == 2 && (unit || bits || imports || device || versions || runtime)));
    test_table();
    test_lookup();
    printf("%zu entries, lookup tests passed\n", sdk_conformances_count());
    if (unit) return 0;
    find_sets();
    if (emit) {
        CHECK(!chdir(argv[2]));
        emit_bits();
        emit_imports();
        emit_device();
        emit_runtime();
        puts("sources emitted");
        return 0;
    }
    const char *base = getenv("TMPDIR");
    CHECK(realpath(base && *base ? base : "/tmp", temp) && !strchr(temp, '\''));
    CHECK(strlcat(temp, "/sdk_conformances.XXXXXX", sizeof(temp)) < sizeof(temp));
    CHECK(mkdtemp(temp) && !atexit(clean_up) && !chdir(temp));
    CHECK(!setenv("TMPDIR", temp, 1)); /* swiftc leaves directories behind */
    bool all = argc == 1;
    if (all || bits) test_bits();
    if (all || imports) test_imports();
    if (all || device) test_device();
    if (all || versions) test_versions();
    if (all || runtime) test_runtime();
    puts("sdk conformance differential tests passed");
    return 0;
}
