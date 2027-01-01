/* Build with -Icompiler, tools/symbol_graph.c and compiler/{arena,lexer,ast,parser}.c.
 * --emit DIR keeps the inputs and JSON. Running check.py there compares them to
 * a fresh symbol graph and import prescan from the local Swift toolchain. */
#define _DARWIN_C_SOURCE
#include "../tools/symbol_graph.h"
#include "../compiler/parser.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "graph check failed at %d: %s\n", __LINE__, #c); exit(1); \
} } while (0)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static const char library[] =
    "/// Supplies a single value.\n"
    "public protocol Source {\n"
    "    associatedtype Element\n"
    "    var value: Element { get }\n"
    "    func read() -> Element\n"
    "}\n"
    "\n"
    "/// A generic \"box\" for values.\n"
    "/// Keeps café and \\ characters.\n"
    "@available(macOS 13.0, *)\n"
    "public struct Box<T: Equatable>: Source {\n"
    "    public typealias Element = T\n"
    "    public let value: T\n"
    "    public init(_ value: T) { self.value = value }\n"
    "    public func read() -> T { value }\n"
    "    private func hiddenMember() {}\n"
    "}\n"
    "\n"
    "extension Box where T: Hashable {\n"
    "    /// Compares the stored value.\n"
    "    public func matches(_ other: T) -> Bool { value == other }\n"
    "}\n"
    "\n"
    "open class Scale {\n"
    "    public init() {}\n"
    "    open func times(_ n: Int) -> Int { n * 2 }\n"
    "}\n"
    "\n"
    "public actor Store {\n"
    "    public private(set) var count: Int = 0\n"
    "    public init() {}\n"
    "    public func step(by delta: Int = 1) async throws -> Int {\n"
    "        count += delta\n"
    "        return count\n"
    "    }\n"
    "}\n"
    "\n"
    "public func pick(_ value: Int) -> Int { value }\n"
    "public func pick(_ value: String) -> String { value }\n"
    "internal struct HiddenType {}\n"
    "fileprivate func hiddenFile() {}\n";

static const char more[] =
    "public final class Child: Scale {}\n"
    "#if FEATURE\n"
    "public struct Included {}\n"
    "#else\n"
    "public struct Alternate {}\n"
    "#endif\n"
    "/**\n"
    " A delivery event.\n"
    " Carries progress or a labeled failure.\n"
    " */\n"
    "@available(macOS, introduced: 13.1, deprecated: 15.2, message: \"Use the event stream\")\n"
    "public enum Event {\n"
    "    case started\n"
    "    case progress(Int)\n"
    "    case failed(code: Int, message: String)\n"
    "}\n"
    "public struct Samples {\n"
    "    public static let capacity: Int = 16\n"
    "    public subscript(_ index: Int) -> Int { index * 2 }\n"
    "}\n";

static const char imports[] =
    "import CoreBits\n"
    "import struct Geometry.Edge\n"
    "@testable import Internals\n"
    "@_exported import Exported\n"
    "@_implementationOnly import Auxiliary\n"
    "#if FEATURE && os(macOS) && arch(arm64)\n"
    "import Enabled\n"
    "#else\n"
    "import Fallback\n"
    "#endif\n"
    "import CoreBits\n"
    "let raw = #\"import FakeValue\"#\n"
    "let text = \"x \\(\"import FakeString\")\"\n"
    "// import FakeLine\n"
    "/* import FakeBlock /* import Nested */ */\n";

static const char more_imports[] =
    "import Geometry\n"
    "import `Literals`\n"
    "#if DEBUG\n"
    "import DebugOnly\n"
    "#elseif !DEBUG && (os(macOS) || os(iOS))\n"
    "import ReleaseOnly\n"
    "#else\n"
    "import Other\n"
    "#endif\n"
    "#if canImport(Transit)\n"
    "import Transit\n"
    "#if targetEnvironment(simulator) && compiler(>=6.0)\n"
    "import SimTransit\n"
    "#endif\n"
    "#endif\n";

/* Compare parsed fields, ignoring toolchain-specific ordering and synthetic members. */
static const char check_symbols[] =
    "import json, subprocess, tempfile\n"
    "from pathlib import Path\n"
    "\n"
    "if not __debug__:\n"
    "    raise RuntimeError('Assertions are required for validation')\n"
    "\n"
    "def unique(pairs):\n"
    "    value = dict(pairs)\n"
    "    assert len(value) == len(pairs), pairs\n"
    "    return value\n"
    "\n"
    "def load(path):\n"
    "    return json.loads(Path(path).read_text(encoding='utf-8'), object_pairs_hook=unique)\n"
    "\n"
    "def run(*args):\n"
    "    return subprocess.check_output(['timeout', '5', 'xcrun', *args], text=True)\n"
    "\n"
    "with tempfile.TemporaryDirectory() as out:\n"
    "    run('swiftc', '-swift-version', '6', '-warnings-as-errors', '-parse-as-library', '-D', 'FEATURE',\n"
    "        '-module-name', 'GraphKit', '-emit-module', '-emit-module-path', out + '/GraphKit.swiftmodule',\n"
    "        '-emit-symbol-graph', '-emit-symbol-graph-dir', out, 'GraphKit.swift', 'More.swift')\n"
    "    ref = load(out + '/GraphKit.symbols.json')\n"
    "\n"
    "def index(g):\n"
    "    return unique([(s['identifier']['precise'], s) for s in g['symbols']])\n"
    "\n"
    "graph = load('GraphKit.symbols.json')\n"
    "symbols = index(graph)\n"
    "expected = {u:s for u,s in index(ref).items() if u.startswith('s:8GraphKit')}\n"
    "assert expected.keys() <= symbols.keys(), expected.keys() - symbols.keys()\n"
    "assert graph['metadata']['formatVersion'] == ref['metadata']['formatVersion']\n"
    "assert graph['metadata']['generator'] and graph['module']['name'] == 'GraphKit'\n"
    "platform = graph['module']['platform']\n"
    "assert platform['architecture'] == 'arm64' and platform['operatingSystem']['name'] == 'macosx'\n"
    "assert platform['operatingSystem']['minimumVersion'] == dict(major=13, minor=2, patch=1)\n"
    "for u, original in expected.items():\n"
    "    s = symbols[u]\n"
    "    assert s['identifier']['interfaceLanguage'] == 'swift'\n"
    "    assert s['kind']['identifier'] == original['kind']['identifier'], u\n"
    "    assert s['pathComponents'] == original['pathComponents'], (u, s['pathComponents'])\n"
    "    assert s['names']['title'] == original['names']['title'], (u, s['names'], original['names'])\n"
    "    assert s['accessLevel'] == original['accessLevel'], u\n"
    "    assert s['declarationFragments'] and all(f['kind'] and 'spelling' in f for f in s['declarationFragments'])\n"
    "    assert s['location']['position'] == original['location']['position'], (u, s['location'])\n"
    "    assert s['location']['uri'].endswith(original['location']['uri'].split('/')[-1])\n"
    "\n"
    "def symbol(*path):\n"
    "    return next(s for s in symbols.values() if s['pathComponents'] == list(path))\n"
    "\n"
    "box = symbol('Box')\n"
    "lines = lambda s: [line['text'] for line in s['docComment']['lines']]\n"
    "assert lines(box) == lines(expected[box['identifier']['precise']])\n"
    "assert any(a['domain'] == 'macOS' and a['introduced']['major'] == 13 for a in box['availability'])\n"
    "assert box['swiftGenerics']['parameters'][0]['name'] == 'T'\n"
    "for s, protocol in [(box, 'Equatable'), (symbol('Box', 'matches(_:)'), 'Hashable')]:\n"
    "    assert any(c['kind'] == 'conformance' and c['lhs'] == 'T' and c['rhs'] == protocol\n"
    "               for c in s['swiftGenerics']['constraints']), s\n"
    "extension = symbol('Box', 'matches(_:)')['swiftExtension']\n"
    "assert extension['extendedModule'] == 'GraphKit' and extension['typeKind'] == 'swift.struct'\n"
    "assert any(c['rhs'] == 'Hashable' for c in extension['constraints'])\n"
    "assert 'actor' in ''.join(f['spelling'] for f in symbol('Store')['declarationFragments'])\n"
    "step = ''.join(f['spelling'] for f in symbol('Store','step(by:)')['declarationFragments'])\n"
    "assert all(word in step for word in ('step', 'async', 'throws', 'Int')), step\n"
    "\n"
    "event = symbol('Event')\n"
    "oracle = expected[event['identifier']['precise']]\n"
    "block = lambda s: '\\n'.join(lines(s)).rstrip()\n"
    "assert block(event) == block(oracle) and len(block(event).splitlines()) == 2\n"
    "paths = (s['pathComponents'] for s in symbols.values())\n"
    "members = {p[1] for p in paths if len(p) == 2 and p[0] == 'Event'}\n"
    "assert members == {'started', 'progress(_:)', 'failed(code:message:)'}, members\n";

static const char check_edges_and_imports[] =
    "\n"
    "def edges(g):\n"
    "    return {(r['source'], r['kind'], r['target']) for r in g['relationships']}\n"
    "\n"
    "internal = {edge for edge in edges(ref) if edge[0] in expected and edge[2] in expected}\n"
    "assert {e[1] for e in internal} >= {'memberOf','conformsTo','requirementOf','inheritsFrom'}\n"
    "assert internal <= edges(graph), internal - edges(graph)\n"
    "assert all(r['source'] in symbols for r in graph['relationships'])\n"
    "assert sum(s['pathComponents'] == ['pick(_:)'] for s in symbols.values()) == 2\n"
    "assert not any(s['names']['title'] == 'Alternate' for s in symbols.values())\n"
    "assert not any('hidden' in s['names']['title'].lower() for s in symbols.values())\n"
    "extra = index(load('Internal.symbols.json'))\n"
    "assert any(s['pathComponents'] == ['Alternate'] for s in extra.values())\n"
    "assert any(s['pathComponents'] == ['HiddenType'] and s['accessLevel'] == 'internal' for s in extra.values())\n"
    "print(len(expected), 'Swift declarations and', len(internal), 'relationships matched')\n"
    "\n"
    "a = next(row for row in event['availability'] if row['domain'] == 'macOS')\n"
    "assert a['message'] == 'Use the event stream'\n"
    "assert (a['introduced']['major'], a['introduced']['minor']) == (13, 1)\n"
    "assert (a['deprecated']['major'], a['deprecated']['minor']) == (15, 2)\n"
    "assert symbol('Samples', 'capacity')['kind']['identifier'] == 'swift.type.property'\n"
    "assert symbol('Samples', 'subscript(_:)')['kind']['identifier'] == 'swift.subscript'\n"
    "sdk = run('--sdk', 'macosx', '--show-sdk-path').strip()\n"
    "args = ['swiftc', '-frontend', '-scan-dependencies', '-import-prescan', '-sdk', sdk,\n"
    "        '-swift-version', '6', '-module-name', 'GraphKit', '-D', 'FEATURE']\n"
    "ref = json.loads(run(*args, 'Imports.swift', 'MoreImports.swift'))\n"
    "implicit = {'Swift','SwiftOnoneSupport','_Concurrency','_StringProcessing','_SwiftConcurrencyShims'}\n"
    "selected = load('Selected.json')\n"
    "imports = [m for m in ref['imports'] if m not in implicit]\n"
    "assert selected['mainModuleName'] == 'GraphKit'\n"
    "assert selected['imports'] == imports, (selected['imports'], imports)\n"
    "modules = selected['modules']\n"
    "assert len(modules) == 6\n"
    "pairs = unique([(key['swift'], value) for key,value in zip(modules[::2], modules[1::2])])\n"
    "assert list(pairs) == ['GraphKit','CoreBits','Geometry']\n"
    "assert pairs['GraphKit']['sourceFiles'] == ['Imports.swift','MoreImports.swift']\n"
    "for name, children in [('GraphKit', imports), ('CoreBits', ['Geometry']), ('Geometry', ['CoreBits'])]:\n"
    "    assert 'swift' in pairs[name]['details']\n"
    "    assert [d['swift'] for d in pairs[name]['directDependencies']] == children\n"
    "records = [r for r in selected['dependencies'] if r['module'] == 'GraphKit']\n"
    "find = lambda name: next(r for r in records if r['imported'] == name)\n"
    "assert find('Geometry')['path'] == 'Imports.swift'\n"
    "assert find('Geometry')['importPath'] == 'Geometry.Edge'\n"
    "assert find('Geometry')['line'] == 2 and find('Geometry')['kind'] == 'struct'\n"
    "assert find('Internals')['testable'] and find('Exported')['exported']\n"
    "assert find('Auxiliary')['implementationOnly']\n"
    "assert sum(r['imported'] == 'CoreBits' for r in records) == 2\n"
    "assert 'FEATURE' in find('Enabled')['condition'] and find('Enabled')['active']\n"
    "assert not find('Fallback')['active'] and not find('Transit')['active']\n"
    "assert all(t in find('SimTransit')['condition'] for t in ('canImport', 'targetEnvironment'))\n"
    "assert set(r['imported'] for r in records if r['active']) == set(imports)\n"
    "all_imports = set(load('Conservative.json')['imports'])\n"
    "assert all_imports == set(imports) | {'Fallback','DebugOnly','Other','Transit','SimTransit'}, all_imports\n"
    "alternate = set(load('Alternate.json')['imports'])\n"
    "assert alternate == (set(imports) - {'Enabled','ReleaseOnly'}) | {'DebugOnly','Fallback','Transit','SimTransit'}\n"
    "print(len(imports), 'explicit imports matched, conditional branches and module cycle passed')\n";

typedef bool Emit(const SwiftGraphUnit *, size_t, const SwiftGraphOptions *,
                  char **, size_t *, SwiftGraphDiagnostic *);

static void write_text(const char *path, const char *first, const char *second) {
    FILE *f = fopen(path, "wb");
    CHECK(f && fputs(first, f) >= 0);
    if (second) CHECK(fputs(second, f) >= 0);
    CHECK(fclose(f) == 0);
}

static void generate(Emit *emit, const char *path, const SwiftGraphUnit *units, size_t count,
                     const SwiftGraphOptions *opts) {
    SwiftGraphDiagnostic diag = {0};
    char *json = NULL, *repeat = NULL;
    size_t len = 0;
    if (!emit(units, count, opts, &json, &len, &diag)) {
        fprintf(stderr, "%s unit %zu: %s\n", path, diag.unit_index, diag.message);
        exit(1);
    }
    CHECK(json && len && strlen(json) == len);
    CHECK(emit(units, count, opts, &repeat, NULL, NULL));
    CHECK(repeat && strcmp(json, repeat) == 0);
    write_text(path, json, NULL);
    free(json);
    free(repeat);
}

static void invalid_inputs(Emit *emit, SwiftGraphOptions opts, const char *malformed) {
    SwiftGraphUnit inputs[] = {
        {NULL, "One.swift", more, sizeof(more) - 1, NULL},
        {NULL, "Two.swift", "x\0y", 3, NULL}
    };
    SwiftGraphDiagnostic diag = {0};
    char sentinel = 0, *json = &sentinel;
    size_t size = 123;
    CHECK(!emit(inputs, COUNT(inputs), &opts, &json, &size, &diag));
    CHECK(!json && !size && diag.unit_index == 1 && diag.message[0]);
    inputs[1].source = malformed;
    inputs[1].length = strlen(malformed);
    json = &sentinel;
    size = 123;
    CHECK(!emit(inputs, COUNT(inputs), &opts, &json, &size, &diag));
    CHECK(!json && !size && diag.unit_index == 1 && diag.message[0]);

    opts.define_count = 1;
    opts.defines = NULL;
    json = &sentinel;
    size = 123;
    CHECK(!emit(inputs, 1, &opts, &json, &size, NULL));
    CHECK(!json && !size);
}

static void emit_fixtures(void) {
    SwiftGraphOptions options = {
        .module_name = "GraphKit", .architecture = "arm64", .vendor = "unknown",
        .operating_system = "macosx", .minimum_version = "13.2.1"
    };
    invalid_inputs(swift_symbol_graph_emit, options, "public struct Broken {\n");
    invalid_inputs(swift_scan_dependencies, options, "#if FEATURE\nimport CoreBits\n");

    static const char memory[] = "public struct InMemory {}\n";
    SwiftGraphUnit unnamed = {NULL, NULL, memory, sizeof(memory) - 1, NULL};
    char *json = NULL;
    CHECK(swift_symbol_graph_emit(&unnamed, 1, &options, &json, NULL, NULL));
    CHECK(json && strstr(json, "InMemory") && !strstr(json, "\"location\""));
    free(json);

    Arena arena;
    arena_init(&arena, 4096);
    ParseResult result = {0};
    const SourceFile *file = parse_source_file(&arena, more, sizeof(more) - 1, &result);
    CHECK(file && result.ok);
    SwiftGraphUnit units[] = {
        {NULL, "GraphKit.swift", library, sizeof(library) - 1, NULL},
        {"GraphKit", "More.swift", more, sizeof(more) - 1, file}
    };
    for (size_t i = 0; i < COUNT(units); ++i) write_text(units[i].path, units[i].source, NULL);
    const char *flags[] = {"FEATURE"};
    options.evaluate_conditionals = true;
    options.defines = flags;
    options.define_count = COUNT(flags);
    generate(swift_symbol_graph_emit, "GraphKit.symbols.json", units, COUNT(units), &options);
    options.include_internal = true;
    options.define_count = 0;
    generate(swift_symbol_graph_emit, "Internal.symbols.json", units, COUNT(units), &options);
    arena_free(&arena);

    static const char core[] = "import Geometry\n";
    /* The main module is present even when its units use the default name. */
    static const char geometry[] =
        "#if canImport(GraphKit)\nimport CoreBits\n#else\nimport Absent\n#endif\n";
    SwiftGraphUnit sources[] = {
        {NULL, "Imports.swift", imports, sizeof(imports) - 1, NULL},
        {NULL, "MoreImports.swift", more_imports, sizeof(more_imports) - 1, NULL},
        {"CoreBits", "Core.swift", core, sizeof(core) - 1, NULL},
        {"Geometry", "Geometry.swift", geometry, sizeof(geometry) - 1, NULL}
    };
    for (size_t i = 0; i < COUNT(sources); ++i) write_text(sources[i].path, sources[i].source, NULL);
    options.include_internal = false;
    options.evaluate_conditionals = false;
    options.operating_system = "macOS";
    generate(swift_scan_dependencies, "Conservative.json", sources, COUNT(sources), &options);
    const char *available[] = {"Transit"};
    options.evaluate_conditionals = true;
    options.define_count = COUNT(flags);
    generate(swift_scan_dependencies, "Selected.json", sources, COUNT(sources), &options);
    flags[0] = "DEBUG";
    options.target_environment = "simulator";
    options.available_modules = available;
    options.available_module_count = COUNT(available);
    generate(swift_scan_dependencies, "Alternate.json", sources, COUNT(sources), &options);
    write_text("check.py", check_symbols, check_edges_and_imports);
}

/* Function types, with the identifiers and spellings that swiftc 6.4.4 gives them. */
static void function_types(void) {
    static const char source[] =
        "public protocol P: AnyObject {}\npublic protocol Q: AnyObject {}\n"
        "public func f01(_ g: () -> Void) {}\n"
        "public func f02(_ g: @escaping () -> Void) {}\n"
        "public func f03(_ g: @Sendable () -> Void) {}\n"
        "public func f04(_ g: @escaping @Sendable () -> Void) {}\n"
        "public func f07(_ g: (@escaping () -> Void) -> Void) {}\n"
        "public func f08(_ g: (@Sendable () -> Void) -> Void) {}\n"
        "public func f10(_ g: (@escaping () -> Void, Int) -> Void) {}\n"
        "public func f11(_ g: @escaping (Int, Int) -> Int) {}\n"
        "public func f12(_ g: @escaping ((Int, Int)) -> Int) {}\n"
        "public func f13(_ g: (() -> Void)?) {}\n"
        "public func f15(_ g: (@Sendable (Int) -> Void)?) {}\n"
        "public func f17(_ g: (inout Int) -> Void) {}\n"
        "public func f22(_ g: inout @Sendable () -> Void) {}\n"
        "public typealias F = () -> Void\npublic func f23(_ g: F) {}\npublic func f24(_ g: @escaping F) {}\n"
        "public func f19() -> @Sendable () -> Void { {} }\n"
        "public func f20() -> (@escaping () -> Void) -> Void { { _ in } }\n"
        "public func f21(_ g: @escaping (inout (Int, Int)) -> Void) {}\n"
        "public struct S {\n    public var a: () -> Void\n    public var b: @Sendable () -> Void\n"
        "    public var e: (@escaping () -> Void) -> Void\n    public var g: (@Sendable () -> Void)?\n}\n";
    static const char *const expected[] = {
        "s:1M3f01yyyyXEF", "s:1M3f02yyyycF", "s:1M3f03yyyyYbXEF", "s:1M3f04yyyyYbcF", "s:1M3f07yyyyycXEF",
        "s:1M3f08yyyyyYbXEXEF", "s:1M3f10yyyyyc_SitXEF", "s:1M3f11yyS2i_SitcF", "s:1M3f12yyS2i_Sit_tcF",
        "s:1M3f13yyyycSgF", "s:1M3f15yyySiYbcSgF", "s:1M3f17yyySizXEF", "s:1M3f19yyYbcyF", "s:1M3f20yyyccyF",
        "s:1M3f21yyySi_Sitz_tcF", "s:1M3f22yyyyYbczF", "s:1M3f23yyyyXEF", "s:1M3f24yyyycF",
        "s:1M1SV1ayycvp", "s:1M1SV1byyYbcvp", "s:1M1SV1eyyyyccvp",
    };
    SwiftGraphOptions options = {.module_name = "M", .architecture = "arm64", .vendor = "unknown",
                                 .operating_system = "macosx", .minimum_version = "15.0"};
    SwiftGraphUnit unit = {NULL, "F.swift", source, sizeof(source) - 1, NULL};
    SwiftGraphDiagnostic diag = {0};
    char *json = NULL;
    if (!swift_symbol_graph_emit(&unit, 1, &options, &json, NULL, &diag)) {
        fprintf(stderr, "function types: %s\n", diag.message);
        exit(1);
    }
    unsigned wrong = 0;
    for (size_t i = 0; i < COUNT(expected); ++i) {
        char quoted[64];
        snprintf(quoted, sizeof(quoted), "\"%s\"", expected[i]);
        if (strstr(json, quoted)) continue;
        fprintf(stderr, "no symbol %s\n", expected[i]);
        ++wrong;
    }
    CHECK(!wrong);
    free(json);
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--emit") == 0) {
        CHECK(chdir(argv[2]) == 0);
        emit_fixtures();
        return 0;
    }
    CHECK(argc == 1);
    function_types();
    int cwd = open(".", O_RDONLY);
    char dir[] = "/tmp/ext-symbol-graph.XXXXXX";
    CHECK(cwd >= 0 && mkdtemp(dir) && chdir(dir) == 0);
    emit_fixtures();
    CHECK(system("timeout 5 python3 check.py") == 0);
    const char *files[] = {
        "GraphKit.swift", "More.swift", "GraphKit.symbols.json", "Internal.symbols.json",
        "Imports.swift", "MoreImports.swift", "Core.swift", "Geometry.swift",
        "Conservative.json", "Selected.json", "Alternate.json", "check.py"
    };
    for (size_t i = 0; i < COUNT(files); ++i) CHECK(remove(files[i]) == 0);
    CHECK(fchdir(cwd) == 0 && close(cwd) == 0 && rmdir(dir) == 0);
    return 0;
}
