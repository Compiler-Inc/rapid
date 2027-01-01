/* Link with swift_interface_emit.c, parser.c, lexer.c, text_literal.c, text_cluster.c, number_literal.c, ast.c and arena.c.
 * Use --emit DIR to retain just the generated interface and Swift fixtures. */
#define _DARWIN_C_SOURCE
#include "../compiler/swift_interface_emit.h"
#include "../compiler/parser.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "swift interface check failed at %d: %s\n", __LINE__, #expr); exit(1); \
} } while (0)

static const char definitions[] =
    "public protocol Source: Sendable {\n"
    "    associatedtype Element: Sendable\n"
    "    var value: Element { get }\n"
    "    func read() async throws -> Element\n"
    "}\n"
    "public struct Box<T: Sendable>: Source {\n"
    "    public typealias Element = T\n"
    "    public let value: T\n"
    "    public init(_ value: T) { self.value = value }\n"
    "    public func read() async throws -> T { value }\n"
    "    public var first: T { value }\n"
    "    public var loaded: T { get async throws { try await read() } }\n"
    "    public subscript(_ index: Int) -> T { value }\n"
    "    private func localOnly() {}\n"
    "}\n"
    "public extension Box where T: Equatable {\n"
    "    func matches(_ other: T) -> Bool { value == other }\n"
    "}\n"
    "@frozen public struct Cache {\n"
    "    public let head: Int\n"
    "    public lazy var page: Int = 9\n"
    "    public var tail: Int\n"
    "    public init(_ n: Int) { head = n; tail = n + 1 }\n"
    "}\n"
    "public enum Level: Int, Sendable {\n"
    "    case low = -2, medium, high = 7\n"
    "}\n"
    "public enum Codes { public typealias Value = Int }\n"
    "public enum Mode: Codes.Value { case fast = 1 }\n"
    "public enum Reply<T: Sendable>: Sendable {\n"
    "    case value(T)\n"
    "    case rejected(code: Int, message: String = \"missing\")\n"
    "    case empty\n"
    "}\n"
    "open class Scale {\n"
    "    public init() {}\n"
    "    open var factor: Int { 2 }\n"
    "    open func times(_ n: Int) -> Int { n * factor }\n"
    "    public private(set) var count: Int = 0\n"
    "    public lazy var cached: Int = 19\n"
    "    public subscript(_ index: Int) -> Int {\n"
    "        get { count + index }\n"
    "        set { count = newValue - index }\n"
    "    }\n"
    "}\n"
    "public actor Ledger {\n"
    "    public nonisolated let id: Int\n"
    "    public private(set) var total: Int\n"
    "    public init(id: Int = 7) { self.id = id; self.total = 0 }\n"
    "    public nonisolated func label() -> String { \"item \\(id)\" }\n"
    "    public func apply(_ f: @Sendable (Int) -> Int) -> Int {\n"
    "        total = f(total)\n"
    "        return total\n"
    "    }\n"
    "    public func snapshot() async throws -> Int { total }\n"
    "}\n"
    "@MainActor public final class Meter {\n"
    "    public private(set) var text: String = \"\"\n"
    "    public init() {}\n"
    "    public func setText(_ s: String = \"ready\") { text = s }\n"
    "}\n"
    "@MainActor public func visit<S: Source>(_ source: S,\n"
    "    using f: @escaping @Sendable (Int) async throws -> Int = { $0 + 1 }\n"
    ") async throws -> Int where S.Element == Int {\n"
    "    let bodyOnly = try await source.read()\n"
    "    return try await f(bodyOnly)\n"
    "}\n"
    "@usableFromInline internal func increment(_ n: Int) -> Int { n + 1 }\n"
    "@inlinable public func bumped(_ n: Int = 40) -> Int {\n"
    "    return increment(increment(n))\n"
    "}\n"
    "private struct SecretDetail { var hidden: String }\n"
    "fileprivate func fileOnly() {}\n"
    "internal let internalOnly = 99\n";

static const char client[] =
    "import Surface\n"
    "final class Triple: Scale {\n"
    "    override var factor: Int { 3 }\n"
    "    override func times(_ n: Int) -> Int { super.times(n) + 1 }\n"
    "}\n"
    "@main struct Client {\n"
    "    @MainActor static func main() async throws {\n"
    "        var cache = Cache(12)\n"
    "        precondition(cache.head == 12 && cache.page == 9 && cache.tail == 13)\n"
    "        cache.page += 3\n"
    "        precondition(cache.page == cache.head && cache.tail == 13)\n"
    "        let box = Box(41)\n"
    "        precondition(box.value == box[0] && box.first == 41 && box.matches(41))\n"
    "        let loaded = try await box.loaded\n"
    "        precondition(loaded == 41)\n"
    "        let answer = try await visit(box)\n"
    "        let custom = try await visit(box) { $0 - 1 }\n"
    "        precondition(answer == 42 && custom == 40 && bumped() == 42)\n"
    "        precondition(Level.medium.rawValue == -1 && Level(rawValue: 7) == .high)\n"
    "        precondition(Level(rawValue: 6) == nil)\n"
    "        let raw: Codes.Value = Mode.fast.rawValue\n"
    "        precondition(raw == 1 && Mode(rawValue: raw) == .fast && Mode(rawValue: 0) == nil)\n"
    "        let reply: Reply<Int> = .rejected(code: 9)\n"
    "        guard case let .rejected(code, message) = reply else { fatalError() }\n"
    "        precondition(code == 9 && message == \"missing\")\n"
    "        let scale = Triple()\n"
    "        precondition(scale.cached == 19)\n"
    "        scale.cached = 27\n"
    "        precondition(scale.cached == 27)\n"
    "        scale[2] = 12\n"
    "        precondition(scale[2] == 12 && scale.count == 10 && scale.factor == 3 && scale.times(3) == 10)\n"
    "        let ledger = Ledger()\n"
    "        precondition(ledger.label() == \"item 7\" && ledger.id == 7)\n"
    "        let a = await ledger.apply { $0 + 7 }\n"
    "        let b = try await ledger.snapshot()\n"
    "        let c = await ledger.total\n"
    "        precondition(a == 7 && a == b && b == c)\n"
    "        let meter = Meter()\n"
    "        meter.setText()\n"
    "        precondition(meter.text == \"ready\")\n"
    "        print(\"textual interface client passed\")\n"
    "    }\n"
    "}\n";

static const char denied[] =
    "import Surface\n"
    "final class Local { var n: Int = 0 }\n"
    "func denied(_ ledger: Ledger, _ meter: Meter, _ local: Local) async {\n"
    "    _ = ledger.total\n"
    "    meter.setText()\n"
    "    _ = await ledger.apply { $0 + local.n }\n"
    "    ledger.total = 1\n"

    "}\n";

static void write_text(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    CHECK(file && fputs(text, file) >= 0 && fclose(file) == 0);
}

static char *read_text(const char *path) {
    FILE *file = fopen(path, "rb");
    CHECK(file && fseek(file, 0, SEEK_END) == 0);
    long size = ftell(file);
    CHECK(size >= 0 && fseek(file, 0, SEEK_SET) == 0);
    char *text = malloc((size_t)size + 1);
    CHECK(text && fread(text, 1, (size_t)size, file) == (size_t)size);
    text[size] = 0;
    CHECK(fclose(file) == 0);
    return text;
}

static void host_target(char triple[256]) {
    FILE *pipe = popen("timeout 5 xcrun swiftc -print-target-info", "r");
    CHECK(pipe);
    char line[1024];
    triple[0] = 0;
    while (fgets(line, sizeof(line), pipe)) {
        const char *key = strstr(line, "\"triple\"");
        if (key) CHECK(sscanf(key, "\"triple\" : \"%255[^\"]\"", triple) == 1);
    }
    CHECK(pclose(pipe) == 0 && triple[0]);
}

static void check_units(void) {
    static const char one[] = "public struct First { public init() {} }\n";
    static const char two[] = "public func second(_ value: First) -> Int { return 17 }\n";
    Arena arena;
    arena_init(&arena, 4096);
    ParseResult result = {0};
    const SourceFile *file = parse_source_file(&arena, one, sizeof(one) - 1, &result);
    CHECK(file && result.ok);
    SwiftInterfaceUnit units[] = {{file, one, sizeof(one) - 1}, {NULL, two, sizeof(two) - 1}};
    SwiftInterfaceOptions opts = {.module_name = "Joined", .disable_library_evolution = true};
    char *text = NULL;
    size_t size = 0;
    CHECK(swift_interface_emit_buf(units, 2, &opts, &text, &size, NULL));
    CHECK(text && size == strlen(text) && strstr(text, "First") && strstr(text, "second"));
    CHECK(!strstr(text, "-target ") && !strstr(text, "-enable-library-evolution"));
    CHECK(!strstr(text, "return 17"));
    free(text);
    arena_free(&arena);
}

static void check_declarations(void) {
    static const char input[] =
        "internal import LocalDependency\n"
        "package import PackageDependency\n"
        "import SharedDependency\n"
        "import SharedDependency\n"
        "@_spi(Extras) import OptionalDependency\n"
        "public enum Scope { internal protocol PrivateMarker {} }\n"
        "public struct Scoped: Scope.PrivateMarker {}\n"
        "#if canImport(Support)\n"
        "public typealias Flag = Bool\n"
        "#else\n"
        "internal let notInAPI = 0\n"
        "#endif\n"
        "internal protocol HiddenBase {}\n"
        "internal protocol HiddenExtra {}\n"
        "public protocol Exposed {}\n"
        "public struct Record: HiddenBase, Exposed {}\n"
        "public struct Plain: HiddenBase {}\n"
        "extension Record: HiddenExtra { public func code() -> Int { 37 } }\n"
        "public struct Info {\n"
        "  @inlinable public var x: Int { get { 42 } @_spi(Debug) set { print(newValue) } }\n"
        "  @inlinable public subscript(i: Int) -> Int { get { i } @_spi(Debug) set {} }\n"
        "  public var flag: Bool { @inlinable get { true } @_spi(Debug) set {} }\n"
        "  public var old: Int { get { 1 } @available(*, unavailable) set {} }\n"
        "}\n"
        "public let start = -17\n"
        "public let steps = [-2, 0, 6]\n"
        "public let labels = [\"first\": 1, \"last\": 2]\n";
    SwiftInterfaceOptions opts = {.module_name = "Declarations"};
    SwiftInterfaceDiagnostic diag = {0};
    char *text = NULL;
    if (!swift_interface_emit_source(input, sizeof(input) - 1, &opts, &text, NULL, &diag)) {
        fprintf(stderr, "declaration emission failed: %s\n", diag.message);
        exit(1);
    }
    CHECK(text && strstr(text, "import SharedDependency"));
    CHECK(!strstr(strstr(text, "SharedDependency") + 1, "SharedDependency"));
    CHECK(!strstr(text, "PrivateMarker") && strstr(text, "public struct Scoped {"));
    CHECK(strstr(text, "import OptionalDependency") && !strstr(text, "@_spi"));
    CHECK(strstr(text, "get { 42 }") && strstr(text, "get { i }") && !strstr(text, "newValue"));
    CHECK(strstr(text, "@inlinable get { true }") && strstr(text, "@available(*, unavailable) set"));
    CHECK(strstr(text, "#if canImport(Support)") && strstr(text, "#endif"));
    CHECK(strstr(text, "typealias Flag") && !strstr(text, "notInAPI"));
    CHECK(!strstr(text, "LocalDependency") && !strstr(text, "PackageDependency"));
    CHECK(!strstr(text, "HiddenBase") && !strstr(text, "HiddenExtra"));
    char *out = text;
    for (char *p = text; *p; ++p) if (!isspace((unsigned char)*p)) *out++ = *p;
    *out = 0;
    CHECK(strstr(text, "structRecord:Exposed{") && strstr(text, "structPlain{"));
    CHECK(strstr(text, "extensionRecord{") && strstr(text, "publicfunccode()"));
    CHECK(strstr(text, "letstart:Int"));
    CHECK(strstr(text, "letsteps:[Int]") || strstr(text, "letsteps:Array<Int>"));
    CHECK(strstr(text, "letlabels:[String:Int]") || strstr(text, "letlabels:Dictionary<String,Int>"));
    CHECK(!strstr(text, "=-17") && !strstr(text, "[-2,") && !strstr(text, "\"first\""));
    free(text);
}

/* Invalid options and failures after partial emission must both preserve the file. */
static void reject_interface(const char *source, SwiftInterfaceOptions opts,
                             const char *path, const char *expected) {
    SwiftInterfaceUnit unit = {NULL, source, strlen(source)};
    SwiftInterfaceDiagnostic diag = {0};
    char sentinel = 0, *invalid = &sentinel;
    size_t length = 1;
    CHECK(!swift_interface_emit_source(source, unit.length, &opts, &invalid, &length, &diag));
    CHECK(!invalid && !length && diag.message[0]);
    CHECK(!swift_interface_emit_file(&unit, 1, &opts, path, &diag));
    char *saved = read_text(path);
    CHECK(strcmp(expected, saved) == 0);
    free(saved);
}

static void generate(void) {
    char target[256];
    host_target(target);
    SwiftInterfaceOptions opts = {.module_name = "Surface", .target_triple = target};
    SwiftInterfaceUnit unit = {NULL, definitions, sizeof(definitions) - 1};
    SwiftInterfaceDiagnostic diag = {0};
    char *text = NULL;
    size_t size = 0;
    if (!swift_interface_emit_source(definitions, unit.length, &opts, &text, &size, &diag)) {
        fprintf(stderr, "interface emission failed: %s\n", diag.message);
        exit(1);
    }
    CHECK(text && size == strlen(text));
    CHECK(strstr(text, "swift-interface-format-version: 1.0"));
    CHECK(strstr(text, "-module-name Surface") && strstr(text, target));
    CHECK(strstr(text, "-enable-library-evolution") && strstr(text, "import _Concurrency"));
    CHECK(strstr(text, "@inlinable") && strstr(text, "@usableFromInline"));
    CHECK(strstr(text, "increment(increment(n))"));
    CHECK(strstr(text, "$__lazy_storage_$_page"));
    CHECK(strstr(text, "@escaping") && strstr(text, "@Sendable"));
    CHECK(!strstr(text, "SecretDetail") && !strstr(text, "internalOnly"));
    CHECK(!strstr(text, "localOnly") && !strstr(text, "fileOnly"));
    CHECK(!strstr(text, "bodyOnly") && !strstr(text, "newValue"));

    const char *path = "Surface.swiftinterface";
    CHECK(swift_interface_emit_file(&unit, 1, &opts, path, &diag));
    SwiftInterfaceOptions bad = opts;
    bad.module_name = "";
    reject_interface(definitions, bad, path, text);
    bad.module_name = "9bad";
    reject_interface(definitions, bad, path, text);
    bad = opts;
    bad.target_triple = "arm64-unknown\nimport Injected";
    reject_interface(definitions, bad, path, text);
    bad = opts;
    bad.compiler_version = "6.4.4\nimport Injected";
    reject_interface(definitions, bad, path, text);
    reject_interface("public struct Broken {\n", opts, path, text);
    reject_interface("public func compute() -> Int { 3 }\npublic let inferred = compute()\n",
                     opts, path, text);
    free(text);
    write_text("Definitions.swift", definitions);
    write_text("Client.swift", client);
    write_text("Denied.swift", denied);
    write_text("MissingTry.swift", "import Surface\n"
               "func reject(_ x: Box<Int>) async { _ = await x.loaded }\n");
}

static void exercise_client(void) {
    CHECK(system("sdk=$(timeout 5 xcrun --sdk macosx --show-sdk-path) && "
                 "timeout 5 xcrun swiftc -frontend -typecheck-module-from-interface "
                 "-sdk \"$sdk\" -module-name Surface Surface.swiftinterface") == 0);
    CHECK(system("timeout 5 xcrun swiftc -parse-as-library -swift-version 6 -warnings-as-errors "
                 "-enable-library-evolution -module-name Surface -emit-object Definitions.swift "
                 "-o Surface.o") == 0);
    CHECK(remove("Definitions.swift") == 0 && access("Surface.swiftmodule", F_OK) != 0);
    CHECK(system("timeout 5 xcrun swiftc -parse-as-library -swift-version 6 -warnings-as-errors "
                 "-I . Client.swift Surface.o -o client") == 0);
    CHECK(system("timeout 5 ./client") == 0);

    /* A successful import must still enforce isolation, sendability and setter access. */
    int rc = system("timeout 5 xcrun swiftc -swift-version 6 -typecheck -I . Denied.swift 2> denied.txt");
    CHECK(rc != -1 && WIFEXITED(rc) && WEXITSTATUS(rc) == 1);
    char *errors = read_text("denied.txt");
    CHECK(strstr(errors, "actor-isolated property") && strstr(errors, "main actor-isolated"));
    CHECK(strstr(errors, "non-Sendable"));
    CHECK(strstr(errors, "'total' setter is inaccessible") || strstr(errors, "'total' is a get-only"));
    free(errors);
    rc = system("timeout 5 xcrun swiftc -swift-version 6 -typecheck -I . MissingTry.swift 2> denied.txt");
    CHECK(rc != -1 && WIFEXITED(rc) && WEXITSTATUS(rc) == 1);
    errors = read_text("denied.txt");
    CHECK(strstr(errors, "property access can throw") && strstr(errors, "loaded"));
    free(errors);
}

int main(int argc, char **argv) {
    check_units();
    check_declarations();
    if (argc == 3 && strcmp(argv[1], "--emit") == 0) {
        CHECK(chdir(argv[2]) == 0);
        generate();
        return 0;
    }
    CHECK(argc == 1);
    int cwd = open(".", O_RDONLY);
    char dir[] = "/tmp/ext-swift-interface.XXXXXX";
    CHECK(cwd >= 0 && mkdtemp(dir) && chdir(dir) == 0);
    generate();
    exercise_client();
    const char *files[] = {"MissingTry.swift", "Surface.swiftinterface", "Surface.o", "Client.swift",
                           "Denied.swift", "denied.txt", "client"};
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) CHECK(remove(files[i]) == 0);
    CHECK(fchdir(cwd) == 0 && close(cwd) == 0 && rmdir(dir) == 0);
    return 0;
}
