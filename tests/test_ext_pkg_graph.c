#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include "../tools/pkg_graph.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static unsigned checks, failures;
#define CHECK(expr) do { \
    ++checks; \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failures; \
    } \
} while (0)
#define COUNT(items) (sizeof(items) / sizeof((items)[0]))

static bool eq(const char *a, const char *b) { return a && b && !strcmp(a, b); }

static bool contains(PgStrings list, const char *name) {
    for (size_t i = 0; i < list.count; ++i)
        if (eq(list.items[i], name)) return true;
    return false;
}

static const PgDependency *dependency(const PgTarget *target, const char *name) {
    if (target)
        for (size_t i = 0; i < target->dependency_count; ++i)
            if (eq(target->dependencies[i].name, name)) return &target->dependencies[i];
    return NULL;
}

static const PgResource *resource(const PgTarget *target, const char *path) {
    if (target)
        for (size_t i = 0; i < target->resource_count; ++i)
            if (eq(target->resources[i].path, path)) return &target->resources[i];
    return NULL;
}

static PgGraph *parse(const char *text, PgFormat format) {
    PgError error = {0};
    PgGraph *g = pg_parse(text, strlen(text), format, &error);
    if (!g) fprintf(stderr, "parse failed at %zu.%zu (%s)\n", error.line, error.column, error.message);
    CHECK(g && error.code == PG_OK);
    return g;
}

static void expect_plan(const PgGraph *g, const PgChanges *changes, const char *const *expected,
                        size_t count, int line) {
    PgPlan plan = {0};
    PgError error = {0};
    PgStatus status = pg_plan(g, changes, &plan, &error);
    bool match = status == PG_OK && plan.count == count && (!count || plan.order);
    for (size_t i = 0; match && i < count; ++i) {
        size_t index = plan.order[i];
        match = index < g->target_count && eq(g->targets[index].name, expected[i]);
    }
    if (!match) {
        fprintf(stderr, "plan at line %d expected %zu targets, got %zu (%s)", line, count, plan.count, error.message);
        for (size_t i = 0; plan.order && i < plan.count; ++i) {
            size_t index = plan.order[i];
            fprintf(stderr, " %s", index < g->target_count ? g->targets[index].name : "?");
        }
        fputc('\n', stderr);
    }
    CHECK(match);
    pg_plan_free(&plan);
}

#define PLAN(g, changes, ...) do { \
    const char *const expected[] = {__VA_ARGS__}; \
    expect_plan((g), (changes), expected, COUNT(expected), __LINE__); \
} while (0)
#define FILE_PLAN(g, path, ...) do { \
    const char *const files[] = {path}; \
    PgChanges single = {.files = files, .file_count = 1}; \
    PLAN((g), &single, __VA_ARGS__); \
} while (0)

static void unchanged(const PgGraph *g, const char *file) {
    PgChanges changes = {.files = &file, .file_count = file ? 1 : 0};
    expect_plan(g, &changes, NULL, 0, __LINE__);
}

static const char manifest[] =
    "// swift-tools-version: 5.9\n"
    "import PackageDescription\n"
    "// .target(name: \"CommentOnly\")\n"
    "let package = Package(\n"
    "  name: \"Workspace\",\n"
    "  products: [\n"
    "    .library(name: \"Toolkit\", type: .dynamic, targets: [\"Base\", \"Logic\"]),\n"
    "    .executable(name: \"Runner\", targets: [\"Command\"]),\n"
    "  ],\n"
    "  dependencies: [.package(path: \"Vendor/remote\")],\n"
    "  targets: [\n"
    "    .target(name: \"Independent\"),\n"
    "    .executableTarget(name: \"Command\", dependencies: [\"Logic\",\n"
    "      .product(name: \"Extras\", package: \"remote\"), .byName(name: \"Third\")],\n"
    "      path: \"Runner\", sources: [\"run.swift\"]),\n"
    "    .testTarget(name: \"LogicTests\", dependencies: [.target(name: \"Logic\")]),\n"
    "    .target(name: \"Logic\", dependencies: [.target(name: \"Base\")],\n"
    "      sources: [\"Model.swift\", \"Sub\"],\n"
    "      resources: [.process(\"Assets\", localization: .default), .copy(\"data.json\")],\n"
    "      swiftSettings: [.define(\"FAST\"), .define(\"TRACE\", .when(configuration: .debug))]),\n"
    "    .target(name: \"Base\", exclude: [\"Generated\", \"Old.swift\"],\n"
    "      swiftSettings: [.define(\"BASE\")]),\n"
    "  ]\n"
    ")\n";

static void test_manifest(void) {
    PgGraph *g = parse(manifest, PG_AUTO);
    if (!g) return;
    CHECK(g->format == PG_SWIFT && eq(g->name, "Workspace") && g->target_count == 5);
    CHECK(!pg_target(g, "CommentOnly") && !pg_product(g, "Missing"));
    CHECK(g->package_count == 1 && eq(g->packages[0].identity, "remote") &&
          eq(g->packages[0].location, "Vendor/remote"));
    const PgProduct *kit = pg_product(g, "Toolkit"), *run = pg_product(g, "Runner");
    CHECK(g->product_count == 2 && kit && kit->kind == PG_LIBRARY &&
          eq(kit->type, "dynamic") && kit->targets.count == 2 &&
          contains(kit->targets, "Logic") && contains(kit->targets, "Base"));
    CHECK(run && run->kind == PG_EXECUTABLE && contains(run->targets, "Command"));
    const PgTarget *base = pg_target(g, "Base"), *model = pg_target(g, "Logic");
    const PgTarget *cmd = pg_target(g, "Command"), *tests = pg_target(g, "LogicTests");
    CHECK(base && model && cmd && tests);
    if (base && model && cmd && tests) {
        CHECK(base->kind == PG_LIBRARY && eq(base->path, "Sources/Base") && !base->explicit_sources);
        CHECK(contains(base->exclude, "Old.swift") && contains(base->exclude, "Generated"));
        CHECK(tests->kind == PG_TEST && eq(tests->path, "Tests/LogicTests"));
        CHECK(cmd->kind == PG_EXECUTABLE && eq(cmd->path, "Runner") && cmd->explicit_sources);
        CHECK(model->explicit_sources && contains(model->sources, "Model.swift") &&
              contains(model->sources, "Sub") && model->resource_count == 2);
        const PgResource *assets = resource(model, "Assets"), *data = resource(model, "data.json");
        CHECK(assets && eq(assets->rule, "process") && eq(assets->localization, "default"));
        CHECK(data && eq(data->rule, "copy"));
        CHECK(model->setting_count == 2 && eq(pg_setting(g, base, "define", NULL), "BASE"));
        CHECK(eq(pg_setting(g, model, "define", "debug"), "TRACE"));
        CHECK(eq(pg_setting(g, model, "define", "release"), "FAST"));
        const PgDependency *dep = dependency(model, "Base");
        CHECK(dep && dep->kind == PG_TARGET && dep->target == (size_t)(base - g->targets));
        CHECK(cmd->prerequisite_count == 1 && cmd->prerequisites[0] == (size_t)(model - g->targets));
        dep = dependency(cmd, "Extras");
        CHECK(dep && dep->kind == PG_PRODUCT && eq(dep->package, "remote") && dep->target == SIZE_MAX);
        dep = dependency(cmd, "Third");
        CHECK(dep && dep->target == SIZE_MAX);
    }

    PLAN(g, NULL, "Independent", "Base", "Logic", "Command", "LogicTests");
    unchanged(g, NULL);
    unchanged(g, "Sources/Base/Generated/Output.swift");
    unchanged(g, "Sources/Base/Old.swift");
    unchanged(g, "Sources/Baseball/Core.swift");
    unchanged(g, "Sources/Logic/Unused.swift");
    FILE_PLAN(g, "Sources/Base/Core.swift", "Base", "Logic", "Command", "LogicTests");
    FILE_PLAN(g, "Sources/Logic/Model.swift", "Logic", "Command", "LogicTests");
    FILE_PLAN(g, "Sources/Logic/Sub/Detail.swift", "Logic", "Command", "LogicTests");
    FILE_PLAN(g, "Sources/Logic/Assets/en.lproj/title.strings", "Logic", "Command", "LogicTests");
    FILE_PLAN(g, "Sources/Logic/data.json", "Logic", "Command", "LogicTests");
    FILE_PLAN(g, "Tests/LogicTests/Case.swift", "LogicTests");
    FILE_PLAN(g, "Runner/run.swift", "Command");
    FILE_PLAN(g, "Package.swift", "Independent", "Base", "Logic", "Command", "LogicTests");
    const char *dirty[] = {"Logic", "Command", "Logic"};
    const char *files[] = {"Runner/run.swift", "Sources/Logic/Model.swift"};
    PgChanges changes = {dirty, COUNT(dirty), files, COUNT(files)};
    PLAN(g, &changes, "Logic", "Command", "LogicTests");
    unchanged(g, NULL);
    PLAN(g, NULL, "Independent", "Base", "Logic", "Command", "LogicTests");
    pg_free(g);
}

static void test_bindings(void) {
    const char *source =
        "let prefix = \"Math\"\n"
        "let module = prefix + \"Core\"\n"
        "let inputs: [Target.Dependency] = [.target(name: \"Native\"), \"System\"]\n"
        "let modules: [Target] = [\n"
        "  .systemLibrary(name: \"System\", pkgConfig: \"number\"),\n"
        "  .binaryTarget(name: \"Native\", path: \"Vendor/Native.xcframework\")]\n"
        "let package = Package(name: prefix, targets: modules + [\n"
        "  .target(name: module, dependencies: inputs, publicHeadersPath: \"include\",\n"
        "    cSettings: [.define(\"LEVEL\", to: \"3\")],\n"
        "    linkerSettings: [.linkedFramework(\"Numbers\")])])";
    PgGraph *g = parse(source, PG_SWIFT);
    if (!g) return;
    const PgTarget *core = pg_target(g, "MathCore"), *native = pg_target(g, "Native");
    const PgTarget *system = pg_target(g, "System");
    CHECK(eq(g->name, "Math") && g->target_count == 3);
    CHECK(system && system->kind == PG_SYSTEM && eq(pg_setting(g, system, "pkgConfig", NULL), "number"));
    CHECK(native && native->kind == PG_BINARY && eq(native->path, "Vendor/Native.xcframework"));
    CHECK(core && core->prerequisite_count == 2 && contains(core->headers, "include") &&
          contains(core->frameworks, "Numbers") && eq(pg_setting(g, core, "define", NULL), "LEVEL=3"));
    PLAN(g, NULL, "System", "Native", "MathCore");
    pg_free(g);
}

static void test_manifest_mutations(void) {
    const char *source =
        "var items: [Target] = [.executableTarget(name: \"Entry\",\n"
        "    dependencies: [.product(name: \"Helpers\", package: choosePackage())],\n"
        "    sources: [\"Start.swift\"] + extraSources())]\n"
        "let saved = items\n"
        "items.append(.target(name: \"Late\"))\n"
        "let package = Package(name: \"Sample\", products: [\n"
        "    .iOSApplication(name: \"Program\", targets: [\"Entry\"]),\n"
        "    .library(name: \"Helpers\", targets: [\"Base\"])], targets: saved)\n"
        "package.targets.append(.target(name: \"Base\"))\n"
        "#if EXTRA\n"
        "package.targets.append(.target(name: \"Conditional\"))\n"
        "#endif\n";
    PgGraph *g = parse(source, PG_SWIFT);
    if (!g) return;
    const PgProduct *program = pg_product(g, "Program");
    CHECK(program && program->kind == PG_APPLICATION && contains(program->targets, "Entry"));
    CHECK(g->target_count == 2 && pg_target(g, "Base") && !pg_target(g, "Late"));
    CHECK(!pg_target(g, "Conditional") && g->unresolved_expressions >= 3);
    const PgTarget *entry = pg_target(g, "Entry");
    const PgDependency *dep = dependency(entry, "Helpers");
    CHECK(pg_product(g, "Helpers") && dep && dep->kind == PG_EXTERNAL && dep->target == SIZE_MAX);
    CHECK(entry && !entry->prerequisite_count && contains(entry->sources, "Start.swift"));
    FILE_PLAN(g, "Sources/Entry/Discovered.swift", "Entry");
    FILE_PLAN(g, "Sources/Base/Value.swift", "Base");
    pg_free(g);
}

/* Target order and file references are intentionally forward. */
static const char project[] =
    "// !$*UTF8*$!\n"
    "{ archiveVersion = 1; objectVersion = 56; objects = {\n"
    "A001 /* Project */ = { isa = PBXProject; mainGroup = A002; "
    "buildConfigurationList = F001; targets = (B001, B002, B003,); };\n"
    "A002 = { isa = PBXGroup; children = (A003, C004, C005,); sourceTree = \"<group>\"; };\n"
    "A003 = { isa = PBXGroup; path = Code; children = (C001, C002, C003,); sourceTree = \"<group>\"; };\n"
    "B001 = { isa = PBXAggregateTarget; name = Everything; dependencies = (E001,); buildPhases = (); };\n"
    "B002 /* Driver */ = { isa = PBXNativeTarget; name = Driver; productName = Driver; "
    "productType = \"org.example.product-type.application\"; buildConfigurationList = F002; "
    "dependencies = (E002,); buildPhases = (D001, D002, D003,); };\n"
    "B003 = { isa = PBXNativeTarget; name = Shared; productName = Shared; productReference = C005; "
    "productType = \"org.example.product-type.framework\"; buildPhases = (D004, D005,); dependencies = (); };\n"
    "C001 = { isa = PBXFileReference; path = \"Start File.swift\"; sourceTree = \"<group>\"; };\n"
    "C002 = { isa = PBXFileReference; path = Shared.swift; sourceTree = \"<group>\"; };\n"
    "C003 = { isa = PBXFileReference; path = Shared.h; sourceTree = \"<group>\"; };\n"
    "C004 = { isa = PBXFileReference; path = Assets/banner.dat; sourceTree = SOURCE_ROOT; };\n"
    "C005 = { isa = PBXFileReference; path = Shared.framework; sourceTree = BUILT_PRODUCTS_DIR; };\n"
    "D001 = { isa = PBXSourcesBuildPhase; files = (AA01 /* Entry */,); };\n"
    "D002 = { isa = PBXResourcesBuildPhase; files = (AA02,); };\n"
    "D003 = { isa = PBXFrameworksBuildPhase; files = (AA03,); };\n"
    "D004 = { isa = PBXSourcesBuildPhase; files = (AA04,); };\n"
    "D005 = { isa = PBXHeadersBuildPhase; files = (AA05,); };\n"
    "AA01 = { isa = PBXBuildFile; fileRef = C001; };\n"
    "AA02 = { isa = PBXBuildFile; fileRef = C004; };\n"
    "AA03 = { isa = PBXBuildFile; fileRef = C005; };\n"
    "AA04 = { isa = PBXBuildFile; fileRef = C002; };\n"
    "AA05 = { isa = PBXBuildFile; fileRef = C003; settings = {ATTRIBUTES = (Public,);}; };\n"
    "E001 = { isa = PBXTargetDependency; target = B002; };\n"
    "E002 = { isa = PBXTargetDependency; target = B003; };\n"
    "F001 = { isa = XCConfigurationList; buildConfigurations = (F101, F102,); };\n"
    "F002 = { isa = XCConfigurationList; buildConfigurations = (F201, F202,); };\n"
    "F101 = { isa = XCBuildConfiguration; name = Debug; buildSettings = {SWIFT_VERSION = 5.9;}; };\n"
    "F102 = { isa = XCBuildConfiguration; name = Release; buildSettings = {SWIFT_VERSION = 5.8;}; };\n"
    "F201 = { isa = XCBuildConfiguration; name = Debug; buildSettings = {SWIFT_VERSION = 6.0;}; };\n"
    "F202 = { isa = XCBuildConfiguration; name = Release; "
    "buildSettings = {SWIFT_VERSION = \"$(inherited)\";}; };\n"
    "}; rootObject = A001; }\n";

static void test_project(void) {
    PgGraph *g = parse(project, PG_AUTO);
    if (!g) return;
    CHECK(g->format == PG_PBX && g->target_count == 3);
    const PgProduct *product = pg_product(g, "Shared");
    CHECK(product && product->kind == PG_FRAMEWORK && contains(product->targets, "Shared"));
    const PgTarget *all = pg_target(g, "Everything");
    const PgTarget *host = pg_target(g, "Driver"), *lib = pg_target(g, "Shared");
    CHECK(all && all->kind == PG_AGGREGATE && all->prerequisite_count == 1);
    CHECK(lib && lib->kind == PG_FRAMEWORK && eq(lib->id, "B003"));
    CHECK(host && host->kind == PG_APPLICATION && eq(host->id, "B002"));
    if (lib && host) {
        CHECK(contains(lib->sources, "Code/Shared.swift") && contains(lib->headers, "Code/Shared.h"));
        CHECK(contains(host->sources, "Code/Start File.swift") && !contains(host->sources, "Code/Shared.swift"));
        CHECK(contains(host->frameworks, "Shared.framework") && resource(host, "Assets/banner.dat"));
        CHECK(host->prerequisite_count == 1 && host->prerequisites[0] == (size_t)(lib - g->targets));
        CHECK(eq(pg_setting(g, NULL, "SWIFT_VERSION", "Debug"), "5.9"));
        CHECK(eq(pg_setting(g, host, "SWIFT_VERSION", "Debug"), "6.0"));
        CHECK(eq(pg_setting(g, host, "SWIFT_VERSION", "Release"), "5.8"));
        CHECK(eq(pg_setting(g, lib, "SWIFT_VERSION", "Debug"), "5.9"));
        CHECK(!pg_setting(g, host, "UNKNOWN_SETTING", "Debug"));
    }
    PLAN(g, NULL, "Shared", "Driver", "Everything");
    unchanged(g, NULL);
    unchanged(g, "Code/Unlisted.swift");
    FILE_PLAN(g, "Code/Shared.swift", "Shared", "Driver", "Everything");
    FILE_PLAN(g, "./Code/Shared.h", "Shared", "Driver", "Everything");
    FILE_PLAN(g, "Code/Start File.swift", "Driver", "Everything");
    FILE_PLAN(g, "Assets/banner.dat", "Driver", "Everything");
    FILE_PLAN(g, "project.pbxproj", "Shared", "Driver", "Everything");
    pg_free(g);
}

static void test_synchronized_inputs(void) {
    /* The package product and an unrelated local target share a name. */
    static const char source[] =
        "{ objects = {\n"
        "A001 = { isa = PBXProject; mainGroup = A002; targets = (B001, B002); "
        "packageReferences = (C001); };\n"
        "A002 = { isa = PBXGroup; children = (A003); sourceTree = \"<group>\"; };\n"
        "A003 = { isa = PBXFileSystemSynchronizedRootGroup; path = Module; "
        "exceptions = (A004); sourceTree = \"<group>\"; };\n"
        "A004 = { isa = PBXFileSystemSynchronizedBuildFileExceptionSet; target = B001; "
        "membershipExceptions = (Ignored.swift, Defaults.json, Info.plist); };\n"
        "B001 = { isa = PBXNativeTarget; name = Consumer; fileSystemSynchronizedGroups = (A003); "
        "buildConfigurationList = F001; buildPhases = (D001, D002); "
        "packageProductDependencies = (C002); };\n"
        "B002 = { isa = PBXNativeTarget; name = Numbers; buildPhases = (); };\n"
        "C001 = { isa = XCLocalSwiftPackageReference; relativePath = Vendor/math; };\n"
        "C002 = { isa = XCSwiftPackageProductDependency; package = C001; productName = Numbers; };\n"
        "D001 = { isa = PBXFrameworksBuildPhase; files = (E001); };\n"
        "D002 = { isa = PBXShellScriptBuildPhase; files = (); "
        "inputPaths = (\"$(SRCROOT)/Module/Defaults.json\"); };\n"
        "E001 = { isa = PBXBuildFile; productRef = C002; platformFilter = ios; };\n"
        "F001 = { isa = XCConfigurationList; buildConfigurations = (F002); };\n"
        "F002 = { isa = XCBuildConfiguration; name = Debug; "
        "buildSettings = { INFOPLIST_FILE = Module/Info.plist; }; };\n"
        "}; rootObject = A001; }";
    PgGraph *g = parse(source, PG_PBX);
    if (!g) return;
    const PgTarget *consumer = pg_target(g, "Consumer");
    CHECK(consumer && contains(consumer->groups, "Module") &&
          contains(consumer->exclude, "Module/Ignored.swift"));
    CHECK(g->package_count == 1 && eq(g->packages[0].identity, "math") &&
          eq(g->packages[0].location, "Vendor/math"));
    const PgDependency *dep = dependency(consumer, "Numbers");
    CHECK(dep && dep->kind == PG_PRODUCT && eq(dep->package, "math") &&
          eq(dep->condition, "ios") && dep->target == SIZE_MAX);
    CHECK(consumer && !consumer->prerequisite_count && contains(consumer->frameworks, "Numbers"));
    CHECK(eq(pg_setting(g, consumer, "INFOPLIST_FILE", "Debug"), "Module/Info.plist"));
    FILE_PLAN(g, "Module/Sub/New.swift", "Consumer");
    unchanged(g, "Module/Ignored.swift");
    FILE_PLAN(g, "Module/Defaults.json", "Consumer");
    FILE_PLAN(g, "Module/Info.plist", "Consumer");
    unchanged(g, "Numbers/Unrelated.swift");
    const char *name = "Numbers";
    PgChanges changes = {.targets = &name, .target_count = 1};
    PLAN(g, &changes, "Numbers");
    pg_free(g);
}

static void reject(const char *text, PgFormat format, PgStatus expected) {
    PgError error = {0};
    PgGraph *g = pg_parse(text, strlen(text), format, &error);
    CHECK(!g && error.code == expected && error.message[0]);
    pg_free(g);
}

static void test_static_forms(void) {
    const char *text =
        "\xef\xbb\xbf/* outer /* note */ */\n"
        "let package: Package = .init(name: #\"Example\"#,\n"
        "    dependencies: [.package(url: \"file:///Vendor/Extra.git\", from: \"2.1.0\")],\n"
        "    targets: [.target(name: \"\\u{43}ore\", path: \".\", exclude: [\"Tests\"],\n"
        "        swiftSettings: [.unsafeFlags([\"-D\", \"CORE\"])])])\n"
        "#if false\n"
        "package.targets.append(.target(name: \"Skip\"))\n"
        "#elseif true\n"
        "package.targets += [.testTarget(name: \"CoreTests\", dependencies: [\"Core\"])]\n"
        "#else\n"
        "package.targets.append(.target(name: \"AlsoSkip\"))\n"
        "#endif\n";
    PgGraph *g = parse(text, PG_AUTO);
    if (g) {
        const PgTarget *core = pg_target(g, "Core");
        CHECK(g->target_count == 2 && !g->unresolved_expressions && eq(g->name, "Example"));
        CHECK(g->package_count == 1 && eq(g->packages[0].identity, "Extra") &&
              eq(g->packages[0].requirement, "from: \"2.1.0\""));
        CHECK(core && eq(pg_setting(g, core, "unsafeFlags", NULL), "-D CORE"));
        FILE_PLAN(g, "Source.swift", "Core", "CoreTests");
        FILE_PLAN(g, "Tests/CoreTests/Example.swift", "CoreTests");
        unchanged(g, "../Elsewhere.swift");
        pg_free(g);
    }
    PgError error;
    text = "\xef\xbb\xbfPackage(\n";
    CHECK(!pg_parse(text, strlen(text), PG_SWIFT, &error) && error.code == PG_SYNTAX &&
          error.offset == 10 && error.line == 1 && error.column == 8);
    reject("#if true\nPackage(name:\"Root\")", PG_SWIFT, PG_SYNTAX);
    reject("Package(name: computeName())", PG_SWIFT, PG_UNSUPPORTED);
    reject("Package(name: \"Bad\\u{d800}\")", PG_SWIFT, PG_SYNTAX);
    reject("let a = b\nlet b = a\nPackage(name: a)", PG_SWIFT, PG_LIMIT);
    reject("{objects={P={isa=PBXProject;targets=(Z);};};rootObject=P;}", PG_PBX, PG_MISSING);
    reject("{objects={X={};X={};};rootObject=X;}", PG_PBX, PG_DUPLICATE);
    reject("{objects={P={isa=PBXProject;name=\"\\UD800\";};};rootObject=P;}", PG_PBX, PG_SYNTAX);
}

static void test_graph_errors(void) {
    PgError error = {0};
    CHECK(!pg_parse(NULL, 0, PG_AUTO, &error) && error.code == PG_INVALID);
    CHECK(!pg_parse("", SIZE_MAX, PG_AUTO, &error) && error.code == PG_LIMIT);
    static const char embedded[] = "let package = Package(\n\0name: \"Bad\")";
    CHECK(!pg_parse(embedded, sizeof(embedded) - 1, PG_AUTO, &error) &&
          error.code == PG_SYNTAX && error.line == 2 && error.column == 1);
    reject("let package = Package(name:\"P\",products:[.library(name:\"Kit\",targets:[\"Missing\"])],"
           "targets:[.target(name:\"Base\")])", PG_SWIFT, PG_MISSING);
    reject("let package = Package(name:\"P\",targets:[.target(name:\"A\"),.target(name:\"A\")])",
           PG_SWIFT, PG_DUPLICATE);
    reject("let package = Package(name:\"P\",targets:[.target(name:\"A\","
           "dependencies:[.target(name:\"Absent\")])])", PG_SWIFT, PG_MISSING);
    reject("let package = Package(name: \"Missing end\", targets: [", PG_SWIFT, PG_SYNTAX);
    reject("{ objects = { A001 = { isa = PBXProject; };", PG_PBX, PG_SYNTAX);

    const char *cycle =
        "let package = Package(name:\"Loop\", targets:[.target(name:\"Free\"),"
        ".target(name:\"North\", dependencies:[\"South\"]),"
        ".target(name:\"South\", dependencies:[\"West\"]),"
        ".target(name:\"West\", dependencies:[\"North\"])])";
    PgGraph *g = parse(cycle, PG_SWIFT);
    if (!g) return;
    PgPlan plan = {0};
    CHECK(pg_plan(g, NULL, &plan, &error) == PG_CYCLE && error.code == PG_CYCLE);
    CHECK(strstr(error.message, "North -> South -> West -> North"));
    pg_plan_free(&plan);
    pg_free(g);
}

static void test_product_edges(void) {
    /* Both the product and explicit dependency contribute Left. Its
     * shared prerequisite must appear only once in a build plan. */
    const char *source =
        "let package = Package(name:\"PartsKit\",products:["
        ".library(name:\"Parts\",targets:[\"Left\",\"Right\"])],targets:["
        ".target(name:\"Client\",dependencies:[\"Parts\",.target(name:\"Left\")]),"
        ".target(name:\"Left\",dependencies:[\"Core\"]),"
        ".target(name:\"Right\",dependencies:[\"Core\"]),"
        ".target(name:\"Core\"),.target(name:\"Other\")])";
    PgGraph *g = parse(source, PG_SWIFT);
    if (!g) return;
    const PgTarget *client = pg_target(g, "Client");
    CHECK(client && client->prerequisite_count == 2);
    PLAN(g, NULL, "Core", "Left", "Right", "Client", "Other");
    const char *name = "Core";
    PgChanges one = {.targets = &name, .target_count = 1};
    PLAN(g, &one, "Core", "Left", "Right", "Client");
    name = "Left";
    PLAN(g, &one, "Left", "Client");
    name = "Client";
    PLAN(g, &one, "Client");
    pg_free(g);
}

static void test_loading(void) {
    char dir[] = "pkg-graph.XXXXXX";
    bool ready = mkdtemp(dir) != NULL;
    CHECK(ready);
    if (!ready) return;
    const char *const names[] = {"Package.swift", "project.pbxproj"};
    const char *const texts[] = {manifest, project};
    for (unsigned i = 0; i < COUNT(names); ++i) {
        char path[128];
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        PgError error = {0};
        PgGraph *g = pg_load(path, &error);
        CHECK(!g && error.code == PG_IO);
        pg_free(g);
        FILE *out = fopen(path, "wb");
        CHECK(out);
        if (!out) continue;
        CHECK(fputs(texts[i], out) >= 0);
        CHECK(!fclose(out));
        if (!i) {
            g = pg_load(dir, &error);
            CHECK(g && g->format == PG_SWIFT && pg_target(g, "Logic"));
            pg_free(g);
        }
        g = pg_load(path, &error);
        CHECK(!unlink(path));
        CHECK(g && g->format == (i ? PG_PBX : PG_SWIFT) && pg_target(g, i ? "Driver" : "Command"));
        pg_free(g);
    }
    char bundle[128], filename[160];
    snprintf(bundle, sizeof(bundle), "%s/Workspace.xcodeproj", dir);
    snprintf(filename, sizeof(filename), "%s/project.pbxproj", bundle);
    bool made = mkdir(bundle, 0700) == 0;
    CHECK(made);
    if (made) {
        FILE *out = fopen(filename, "wb");
        CHECK(out);
        if (out) {
            CHECK(fputs(project, out) >= 0);
            CHECK(!fclose(out));
            PgGraph *g = pg_load(bundle, NULL);
            CHECK(g && g->format == PG_PBX && eq(g->name, "Workspace"));
            if (g) {
                char input[128];
                snprintf(input, sizeof(input), "%s/Code/Shared.swift", dir);
                FILE_PLAN(g, input, "Shared", "Driver", "Everything");
                FILE_PLAN(g, "$(PROJECT_DIR)/Code/Shared.h", "Shared", "Driver", "Everything");
                pg_free(g);
            }
            CHECK(!unlink(filename));
        }
        CHECK(!rmdir(bundle));
    }
    /* Absolute edits in a sibling directory must match the same target
     * as relative edits even when the source has already been removed. */
    char cwd[4096];
    if (getcwd(cwd, sizeof(cwd))) {
        char package[4352], path[4608], file[4352];
        snprintf(package, sizeof(package), "%s/%s", cwd, dir);
        snprintf(path, sizeof(path), "%s/Package.swift", package);
        FILE *out = fopen(path, "wb");
        CHECK(out);
        if (out) {
            CHECK(fputs("Package(name:\"Root\", targets:[.target(name:\"Core\", path:\"../Shared\","
                        "exclude:[\"Derived\"]), .target(name:\"Main\")])", out) >= 0);
            CHECK(!fclose(out));
            PgGraph *g = pg_load(package, NULL);
            CHECK(g && g->target_count == 2);
            if (g) {
                snprintf(file, sizeof(file), "%s/Shared/Type.swift", cwd);
                FILE_PLAN(g, file, "Core");
                FILE_PLAN(g, "../Shared/Type.swift", "Core");
                snprintf(file, sizeof(file), "%s/Shared/Derived/Type.swift", cwd);
                unchanged(g, file);
                snprintf(path, sizeof(path), "%s/Sources/Main/Test.swift", package);
                FILE_PLAN(g, path, "Main");
                pg_free(g);
            }
            snprintf(path, sizeof(path), "%s/Package.swift", package);
            CHECK(!unlink(path));
        }
    }
    CHECK(!rmdir(dir));
}

/* Declare a long chain in reverse order so the last target is ready first. */
static char *chain(size_t count) {
    if (!count || count > (SIZE_MAX - 128) / 96) return NULL;
    size_t cap = 128 + 96 * count;
    char *source = malloc(cap);
    if (!source) return NULL;
    strcpy(source, "let package = Package(name:\"Generated\",targets:[\n");
    size_t used = strlen(source);
    for (size_t i = count - 1; i; --i) {
        int n = snprintf(source + used, cap - used,
                         ".target(name:\"T%zu\",dependencies:[\"T%zu\"]),\n", i, i - 1);
        if (n < 0 || (size_t)n >= cap - used) {
            free(source);
            return NULL;
        }
        used += (size_t)n;
    }
    strcpy(source + used, ".target(name:\"T0\")])\n");
    return source;
}

static bool ordered(const PgGraph *g, const PgPlan *plan, size_t first) {
    if (first > g->target_count || plan->count != g->target_count - first) return false;
    for (size_t i = 0; i < plan->count; ++i) {
        char name[32];
        snprintf(name, sizeof(name), "T%zu", first + i);
        size_t index = plan->order[i];
        if (index >= g->target_count || index != g->target_count - first - i - 1 ||
            pg_target(g, name) != &g->targets[index]) return false;
    }
    return true;
}

static void test_large(void) {
    enum { TARGETS = 2048 };
    char *source = chain(TARGETS);
    CHECK(source);
    if (!source) return;
    PgGraph *g = parse(source, PG_SWIFT);
    free(source);
    if (g) {
        CHECK(g->target_count == TARGETS);
        PgPlan plan = {0};
        PgError error = {0};
        CHECK(pg_plan(g, NULL, &plan, &error) == PG_OK && ordered(g, &plan, 0));
        pg_plan_free(&plan);
        const char *file = "Sources/T1024/Value.swift";
        PgChanges changes = {.files = &file, .file_count = 1};
        CHECK(pg_plan(g, &changes, &plan, &error) == PG_OK && ordered(g, &plan, TARGETS / 2));
        pg_plan_free(&plan);
        FILE_PLAN(g, "Sources/T2047/Final.swift", "T2047");
        pg_free(g);
    }
}

static void invalid_changes(const PgGraph *g, PgChanges changes, PgStatus expected) {
    PgPlan plan = {0};
    PgError error = {0};
    PgStatus actual = pg_plan(g, &changes, &plan, &error);
    if (actual != expected)
        fprintf(stderr, "expected %s, got %s (%s)\n",
                pg_status_string(expected), pg_status_string(actual), error.message);
    CHECK(actual == expected && error.code == expected && !plan.count);
    pg_plan_free(&plan);
}

static void test_changes(void) {
    PgGraph *g = parse(manifest, PG_SWIFT);
    if (!g) return;
    FILE_PLAN(g, "./Sources//Logic/./Sub/Item.swift", "Logic", "Command", "LogicTests");
    FILE_PLAN(g, "Sources/Base/Generated/../New.swift", "Base", "Logic", "Command", "LogicTests");
    unchanged(g, "./Sources/Base/Temp/../Generated/Skip.swift");
    unchanged(g, "Sources/Logic/Sub/../Unlisted.swift");
    const char *bad[] = {"Base", NULL};
    const char *missing[] = {"Logic", "Missing"};
    invalid_changes(g, (PgChanges){.target_count = 1}, PG_INVALID);
    invalid_changes(g, (PgChanges){.file_count = 1}, PG_INVALID);
    invalid_changes(g, (PgChanges){.targets = bad, .target_count = COUNT(bad)}, PG_INVALID);
    invalid_changes(g, (PgChanges){.files = bad, .file_count = COUNT(bad)}, PG_INVALID);
    invalid_changes(g, (PgChanges){.targets = missing, .target_count = COUNT(missing)}, PG_MISSING);
    unchanged(g, NULL);
    FILE_PLAN(g, "./Runner/run.swift", "Command");
    pg_free(g);
}

/* Edges are recorded before serialization. Compute reachability from these
 * masks, independently of the parser's edges and the planner's order. */
enum { DAG_MAX = 18 };

static uint32_t dag_random(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static bool dag_plan(const PgGraph *g, const PgChanges *changes, uint32_t seeds,
                     const uint32_t *reach) {
    uint32_t expected = seeds, seen = 0;
    for (size_t i = 0; i < g->target_count; ++i)
        if (reach[i] & seeds) expected |= 1u << i;
    PgError error = {0};
    PgPlan plan = {0};
    bool ok = pg_plan(g, changes, &plan, &error) == PG_OK && (!plan.count || plan.order);
    for (size_t i = 0; ok && i < plan.count; ++i) {
        size_t id = plan.order[i];
        if (id >= g->target_count) { ok = false; break; }
        uint32_t bit = 1u << id;
        ok = !(seen & bit) && !(reach[id] & expected & ~seen);
        seen |= bit;
    }
    if (!ok || seen != expected)
        fprintf(stderr, "DAG seeds=%x expected=%x seen=%x (%s)\n",
                (unsigned)seeds, (unsigned)expected, (unsigned)seen, error.message);
    pg_plan_free(&plan);
    return ok && expected == seen;
}

static bool dag_case(uint32_t *state) {
    unsigned n = 3 + dag_random(state) % (DAG_MAX - 2);
    unsigned permutation[DAG_MAX];
    uint32_t edges[DAG_MAX] = {0}, reach[DAG_MAX];
    for (unsigned i = 0; i < n; ++i) {
        unsigned j = dag_random(state) % (i + 1);
        if (j != i) permutation[i] = permutation[j];
        permutation[j] = i;
    }
    unsigned density = dag_random(state) % 90;
    for (unsigned i = 1; i < n; ++i)
        for (unsigned j = 0; j < i; ++j)
            if (i == 1 || dag_random(state) % 100 < density)
                edges[permutation[i]] |= 1u << permutation[j];

    char source[8192];
    size_t used = 0;
#define APPEND(...) do { \
    int length = snprintf(source + used, sizeof(source) - used, __VA_ARGS__); \
    if (length < 0 || (size_t)length >= sizeof(source) - used) return false; \
    used += (size_t)length; \
} while (0)
    APPEND("let package = Package(name:\"Graph\",targets:[\n");
    for (unsigned i = 0; i < n; ++i) {
        APPEND(".target(name:\"N%u\",dependencies:[", i);
        for (unsigned j = 0; j < n; ++j)
            if (edges[i] & (1u << j)) APPEND("\"N%u\",\"N%u\",", j, j);
        APPEND("]),\n");
    }
    APPEND("])");
#undef APPEND

    PgGraph *g = parse(source, PG_SWIFT);
    if (!g) return false;
    bool ok = g->target_count == n;
    for (unsigned i = 0; ok && i < n; ++i) {
        const PgTarget *t = &g->targets[i];
        uint32_t remaining = edges[i];
        for (size_t j = 0; j < t->prerequisite_count; ++j) {
            size_t id = t->prerequisites[j];
            if (id >= n || !(remaining & (1u << id))) { ok = false; break; }
            remaining &= ~(1u << id);
        }
        if (remaining) ok = false;
    }
    memcpy(reach, edges, sizeof(edges));
    for (unsigned k = 0; k < n; ++k)
        for (unsigned i = 0; i < n; ++i)
            if (reach[i] & (1u << k)) reach[i] |= reach[k];

    unsigned a = dag_random(state) % n;
    unsigned b = dag_random(state) % n;
    char name[16], path[64];
    snprintf(name, sizeof(name), "N%u", a);
    snprintf(path, sizeof(path), "Sources/N%u/Change.swift", b);
    const char *targets[] = {name, name};
    const char *files[] = {path, "Sources/Unrelated/Other.swift"};
    PgChanges by_name = {.targets = targets, .target_count = COUNT(targets)};
    PgChanges by_file = {.files = files, .file_count = COUNT(files)};
    PgChanges both = {targets, COUNT(targets), files, COUNT(files)};
    ok = ok && dag_plan(g, NULL, (1u << n) - 1, reach) &&
         dag_plan(g, &by_name, 1u << a, reach) && dag_plan(g, &by_file, 1u << b, reach) &&
         dag_plan(g, &both, (1u << a) | (1u << b), reach);
    pg_free(g);
    return ok;
}

static void test_dags(void) {
    uint32_t state = UINT32_C(0x71c5da26);
    for (unsigned i = 0; i < 160; ++i) {
        uint32_t seed = state;
        bool ok = dag_case(&state);
        if (!ok) fprintf(stderr, "DAG %u failed with seed %08x\n", i, (unsigned)seed);
        CHECK(ok);
    }
}

static int bench(const char *path) {
    char *source = path ? NULL : chain(10000);
    if (!path && !source) return 1;
    PgError error = {0};
    clock_t start = clock();
    PgGraph *g = path ? pg_load(path, &error) : pg_parse(source, strlen(source), PG_SWIFT, &error);
    clock_t parsed = clock();
    PgPlan plan = {0};
    PgStatus status = g ? pg_plan(g, NULL, &plan, &error) : error.code;
    clock_t planned = clock();
    bool ok = g && status == PG_OK && plan.count == g->target_count;
    if (!ok) {
        fprintf(stderr, "%s at %zu.%zu (%s)\n", pg_status_string(status), error.line, error.column, error.message);
    } else {
        size_t edges = 0;
        for (size_t i = 0; i < g->target_count; ++i) {
            const PgTarget *t = &g->targets[i];
            edges += t->prerequisite_count;
            if (pg_target(g, t->name) != t) ok = false;
        }
        clock_t looked_up = clock();
        if (!path && (g->target_count != 10000 || !ordered(g, &plan, 0))) ok = false;
        printf("targets=%zu products=%zu edges=%zu planned=%zu unresolved=%zu "
               "parse_ms=%.3f plan_ms=%.3f lookup_ms=%.3f\n",
               g->target_count, g->product_count, edges, plan.count, g->unresolved_expressions,
               1000.0 * (parsed - start) / CLOCKS_PER_SEC,
               1000.0 * (planned - parsed) / CLOCKS_PER_SEC,
               1000.0 * (looked_up - planned) / CLOCKS_PER_SEC);
    }
    pg_plan_free(&plan);
    pg_free(g);
    free(source);
    return ok ? 0 : 1;
}

static void test_traits(void) {
    PgGraph *g = parse(
        "// swift-tools-version: 6.1\n"
        "import PackageDescription\n"
        "let shared = [\"Shared\"]\n"
        "let package = Package(\n"
        "  name: \"TraitsPkg\",\n"
        "  traits: [\n"
        "    .trait(name: \"Alpha\", description: \"A\", enabledTraits: [\"Beta\", \"Shared\"]),\n"
        "    Trait.trait(name: \"Beta\", enabledTraits: [\"Alpha\", \"Gamma\"]),\n"
        "    .trait(name: \"Gamma\", enabledTraits: shared),\n"
        "    .trait(name: \"OptionalOnly\", description: \"Not default\"),\n"
        "    \"StringTrait\",\n"
        "    Trait.default(enabledTraits: [\"Alpha\"]),\n"
        "  ],\n"
        "  targets: [.target(name: \"Core\")]\n"
        ")\n"
        "package.traits.append(.trait(name: \"Late\", description: \"L\"))\n"
        "package.traits += [.default(enabledTraits: [\"Late\"])]\n",
        PG_SWIFT);
    if (g) {
        CHECK(g->unresolved_expressions == 0);
        CHECK(g->default_traits.count == 5);
        CHECK(contains(g->default_traits, "Alpha"));
        CHECK(contains(g->default_traits, "Beta"));
        CHECK(contains(g->default_traits, "Gamma"));
        CHECK(contains(g->default_traits, "Shared"));
        CHECK(contains(g->default_traits, "Late"));
        CHECK(!contains(g->default_traits, "OptionalOnly"));
        CHECK(!contains(g->default_traits, "StringTrait"));
        CHECK(!contains(g->default_traits, "default"));
        pg_free(g);
    }

    PgGraph *none = parse(
        "let package = Package(\n"
        "  name: \"NoDefaults\",\n"
        "  traits: [.trait(name: \"Extra\", description: \"Opt-in\")],\n"
        "  targets: [.target(name: \"Core\")]\n"
        ")\n",
        PG_SWIFT);
    if (none) {
        CHECK(none->unresolved_expressions == 0);
        CHECK(none->default_traits.count == 0);
        pg_free(none);
    }
}

int main(int argc, char **argv) {
    if ((argc == 2 || argc == 3) && !strcmp(argv[1], "--bench"))
        return bench(argc == 3 ? argv[2] : NULL);
    if (argc != 1) {
        fprintf(stderr, "usage: %s [--bench [path]]\n", argv[0]);
        return 2;
    }
    test_manifest();
    test_bindings();
    test_manifest_mutations();
    test_traits();
    test_project();
    test_synchronized_inputs();
    test_product_edges();
    test_graph_errors();
    test_static_forms();
    test_loading();
    test_changes();
    test_dags();
    test_large();
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
