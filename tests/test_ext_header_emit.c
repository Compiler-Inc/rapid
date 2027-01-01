#include "../compiler/parser.h"
#include "../compiler/swift_header_emit.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Pass a header path to also exercise file emission and syntax-check the result externally. */
static const char fixture[] =
    "import Foundation\n"
    "@objc extension Node {\n"
    "    func refresh(_ sender: Node?) {}\n"
    "}\n"
    "extension Leaf: Inspectable { @objc func inspect() {} }\n"
    "@objc(BRInspectable) protocol Inspectable: AnyObject { func inspect() }\n"
    "class Leaf: Mid, Listener {\n"
    "    var isActive: Bool { return true }\n"
    "    func ready(_ node: Node) {}\n"
    "    func accept(_ value: Int) {}\n"
    "    override func apply(_ mode: Mode, to target: Node) {}\n"
    "}\n"
    "class Mid: Node {}\n"
    "@objc(BRListener) protocol Listener: RootListener {\n"
    "    var isActive: Bool { get }\n"
    "    @objc(receiveValue:) func accept(_ value: Int)\n"
    "    @objc optional func changed(_ mode: Mode)\n"
    "}\n"
    "@objc(BRNode) @objcMembers class Node: NSObject {\n"
    "    let identifier: String\n"
    "    let tags = [String]()\n"
    "    let metadata = [String: String]()\n"
    "    func localOnly<T>(_ t: T) {}\n"
    "    @objc(caption) var title: String?\n"
    "    weak var delegate: Listener?\n"
    "    unowned var owner: Node?\n"
    "    var available: Bool {\n"
    "        @objc(isAvailable) get { return true }\n"
    "        @objc(setAvailable:) set {}\n"
    "    }\n"
    "    var callback: ((Bool, String?) -> Void)?\n"
    "    var payload: PayloadHandler = nil\n"
    "    var legacy: Node!\n"
    "    private(set) var revision: Int = 0\n"
    "    class var version: UInt { return 7 }\n"
    "    var client: Leaf?\n"
    "    var mode: Mode = .idle\n"
    "    private var privateValue: Int = 0\n"
    "    @nonobjc func swiftOnly() {}\n"
    "    init(identifier: String, count: Int) {\n"
    "        self.identifier = identifier\n"
    "        super.init()\n"
    "    }\n"
    "    @objc(initWithToken:) convenience init?(token: String) {\n"
    "        self.init(identifier: token, count: 0)\n"
    "    }\n"
    "    convenience init(from source: String) { self.init(identifier: source, count: 1) }\n"
    "    @objc(applyMode:toNode:) func apply(_ mode: Mode, to target: Node) {}\n"
    "    func load(from source: Node) {}\n"
    "    func setValue(forKey key: String) {}\n"
    "    func schedule(_ action: @escaping (Int, String?) -> Void) {}\n"
    "    func send(_ text: String, completion: @escaping (Bool) -> Void) throws {}\n"
    "    func combine(_ first: Int, _ second: Int) {}\n"
    "    func fetch() async throws -> String { return identifier }\n"
    "    func record(value: Int, note: String?) -> Bool { return true }\n"
    "    func find(_ key: String) -> Node? { return nil }\n"
    "    static func answer() -> Int { return 42 }\n"
    "    class func build(_ key: String) -> Node { return Node(identifier: key, count: 0) }\n"
    "    func validate() throws {}\n"
    "}\n"
    "@objc protocol RootListener: AnyObject {\n"
    "    func ready(_ node: Node)\n"
    "}\n"
    "@objc(BRMode) enum Mode: Int {\n"
    "    case idle = -2\n"
    "    case running\n"
    "    case done = 8\n"
    "    @objc(BRTimeout) case expired = 9\n"
    "}\n"
    "@frozen @objc public enum SmallCode: UInt8 {\n"
    "    case first = 2, second\n"
    "}\n"
    "@objc enum WideCode: UInt64 {\n"
    "    case mask = 0b1010_0101, tag = 0xCA_FE, count = 1_000_000\n"
    "    case high = 18_446_744_073_709_551_615\n"
    "}\n"
    "@objc enum SignedCode: Int64 {\n"
    "    case low = -9_223_372_036_854_775_808, next\n"
    "}\n"
    "typealias PayloadHandler = ((String) -> Void)?\n"
    "struct Unbridged { var count: Int }\n";

static unsigned checks, failures;

#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

static SourceFile *parse(Arena *arena, const char *source) {
    ParseResult result = {0};
    SourceFile *sf = parse_source_file(arena, source, (uint32_t)strlen(source), &result);
    CHECK(sf && result.ok);
    if (!result.ok) {
        fprintf(stderr, "parse errors: %u, first: %s\n", result.error_count,
                result.first_error.msg ? result.first_error.msg : "unknown");
        return NULL;
    }
    return sf;
}

/* Ignore formatting differences while retaining selector, pointer and block punctuation. */
static void remove_spaces(char *s) {
    char *out = s;
    for (; *s; ++s) {
        if (!isspace((unsigned char)*s)) *out++ = *s;
    }
    *out = '\0';
}

static bool precedes(const char *s, const char *first, const char *second) {
    const char *a = strstr(s, first);
    const char *b = strstr(s, second);
    return a && b && a < b;
}

static bool property_has(const char *s, const char *declarator, const char *attribute) {
    while ((s = strstr(s, "@property("))) {
        const char *close = strchr(s, ')');
        const char *end = strchr(s, ';');
        if (!close || !end || close >= end) return false;
        const char *attr = strstr(s, attribute);
        const char *decl = strstr(close + 1, declarator);
        if (attr && attr < close && decl && decl < end) return true;
        s = end + 1;
    }
    return false;
}

static void check_declarations(char *h) {
    remove_spaces(h);
    CHECK(strstr(h, "#ifndefBRIDGEFIXTURE_SWIFT_H"));
    CHECK(strstr(h, "#import<Foundation/Foundation.h>"));
    CHECK(strstr(h, "SWIFT_CLASS(") && strstr(h, "SWIFT_PROTOCOL(") && strstr(h, "SWIFT_ENUM("));
    CHECK(precedes(h, "@classBRNode;", "ready:(BRNode*"));
    CHECK(precedes(h, "@classLeaf;", "Leaf*_Nullableclient"));
    CHECK(precedes(h, "@protocolBRListener;", "id<BRListener>"));
    CHECK(precedes(h, "BRModeIdle=-2", "changed:("));
    CHECK(precedes(h, "ready:(BRNode*", "@protocolBRListener<RootListener>"));
    CHECK(precedes(h, "@protocolBRListener<RootListener>", "@interfaceLeaf:Mid<BRListener>"));
    CHECK(precedes(h, "@interfaceBRNode:NSObject", "@interfaceMid:BRNode"));
    CHECK(precedes(h, "@interfaceMid:BRNode", "@interfaceLeaf:Mid<BRListener>"));
    CHECK(precedes(h, "@interfaceBRNode:NSObject", "@interfaceBRNode("));
    const char *category = strstr(h, "@interfaceLeaf(");
    CHECK(category && precedes(category, "<BRInspectable>", "@end"));
    CHECK(category && precedes(category, "-(void)inspect;", "@end"));
    CHECK(strstr(h, "BRModeRunning=-1") && strstr(h, "BRModeDone=8"));
    CHECK(strstr(h, "BRTimeout=9") && !strstr(h, "BRModeExpired"));
    CHECK(strstr(h, "typedefSWIFT_ENUM(uint8_t,SmallCode,closed)"));
    CHECK(strstr(h, "SmallCodeFirst=2") && strstr(h, "SmallCodeSecond=3"));
    CHECK(strstr(h, "WideCodeMask=165") && strstr(h, "WideCodeTag=51966") && strstr(h, "WideCodeCount=1000000"));
    CHECK(strstr(h, "WideCodeHigh=18446744073709551615") || strstr(h, "WideCodeHigh=UINT64_MAX"));
    CHECK(strstr(h, "SignedCodeLow=INT64_MIN") || strstr(h, "SignedCodeLow=(-9223372036854775807"));
    CHECK(strstr(h, "SignedCodeNext=-9223372036854775807"));
    CHECK(strstr(h, "@optional-(void)changed:(BRMode)") ||
          strstr(h, "@optional-(void)changed:(enumBRMode)"));
    CHECK(property_has(h, "BOOLisActive", "readonly"));
    CHECK(property_has(h, "NSString*_Nonnullidentifier", "readonly"));
    CHECK(property_has(h, "NSArray*_Nonnulltags", "copy"));
    CHECK(property_has(h, "NSDictionary*_Nonnullmetadata", "copy"));
    CHECK(!strstr(h, "localOnly"));
    CHECK(property_has(h, "NSString*_Nullablecaption", "copy"));
    CHECK(property_has(h, "id<BRListener>_Nullabledelegate", "weak"));
    CHECK(property_has(h, "BRNode*_Nullableowner", "assign") ||
          property_has(h, "BRNode*_Nullableowner", "unsafe_unretained"));
    CHECK(property_has(h, "BOOLavailable", "getter=isAvailable"));
    CHECK(property_has(h, "BOOLavailable", "setter=setAvailable:"));
    CHECK(property_has(h, "void(^_Nullablecallback)(BOOL,NSString*_Nullable)", "copy"));
    CHECK(property_has(h, "void(^_Nullablepayload)(NSString*_Nonnull)", "copy"));
    CHECK(strstr(h, "BRNode*_Null_unspecifiedlegacy"));
    CHECK(property_has(h, "NSIntegerrevision", "readonly"));
    CHECK(property_has(h, "NSUIntegerversion", "class"));
    CHECK(property_has(h, "NSUIntegerversion", "readonly"));
    CHECK(strstr(h, "BRModemode;"));
    CHECK(strstr(h, "initWithIdentifier:(NSString*_Nonnull)identifiercount:(NSInteger)count"));
    CHECK(strstr(h, "OBJC_DESIGNATED_INITIALIZER"));
    CHECK(strstr(h, "-(nullableinstancetype)initWithToken:(NSString*_Nonnull)token") ||
          strstr(h, "-(instancetype_Nullable)initWithToken:(NSString*_Nonnull)token"));
    CHECK(strstr(h, "initFrom:(NSString*_Nonnull)source"));
    CHECK(strstr(h, "-(void)loadFrom:(BRNode*_Nonnull)source"));
    CHECK(strstr(h, "-(void)setValueForKey:(NSString*_Nonnull)key"));
    CHECK(strstr(h, "-(void)schedule:(void(^_Nonnull)(NSInteger,NSString*_Nullable))action"));
    CHECK(strstr(h, "-(BOOL)send:(NSString*_Nonnull)texterror:(NSError*_Nullable*_Nullable)error"
                    "completion:(void(^_Nonnull)(BOOL))completion"));
    CHECK(strstr(h, "-(void)combine:(NSInteger)first:(NSInteger)second"));
    CHECK(strstr(h, "-(void)fetchWithCompletionHandler:(void(^_Nonnull)") &&
          strstr(h, "NSString*_Nullable,NSError*_Nullable"));
    const char *selector = strstr(h, "-(void)applyMode:(BRMode)") ?
        "-(void)applyMode:(BRMode)modetoNode:(BRNode*_Nonnull)target" :
        "-(void)applyMode:(enumBRMode)modetoNode:(BRNode*_Nonnull)target";
    CHECK(precedes(h, selector, "@interfaceLeaf:Mid"));
    const char *leaf = strstr(h, "@interfaceLeaf:Mid");
    CHECK(leaf && precedes(leaf, selector, "@end"));
    const char *listener = strstr(h, "@protocolBRListener<RootListener>");
    const char *alias = "-(void)receiveValue:(NSInteger)value";
    CHECK(listener && precedes(listener, alias, "@end"));
    CHECK(leaf && precedes(leaf, alias, "@end"));
    CHECK(strstr(h, "-(BOOL)recordWithValue:(NSInteger)valuenote:(NSString*_Nullable)note"));
    CHECK(strstr(h, "-(BRNode*_Nullable)find:(NSString*_Nonnull)key"));
    CHECK(strstr(h, "+(NSInteger)answer;"));
    CHECK(strstr(h, "+(BRNode*_Nonnull)build:(NSString*_Nonnull)key"));
    CHECK(strstr(h, "-(BOOL)validateAndReturnError:(NSError*_Nullable*_Nullable)error"));
    CHECK(strstr(h, "-(void)refresh:(BRNode*_Nullable)sender"));
    CHECK(!strstr(h, "privateValue") && !strstr(h, "swiftOnly") && !strstr(h, "Unbridged"));
    CHECK(!strstr(h, "@interfaceNode:") && !strstr(h, "id<Listener>"));
}

static void check_output_file(const SourceFile *sf, const SwiftHeaderEmitOptions *opts,
                              const char *path, const char *expected, size_t length) {
    bool ok = swift_header_emit_file(sf, opts, path);
    CHECK(ok);
    if (!ok) return;
    FILE *fp = fopen(path, "rb");
    CHECK(fp);
    if (!fp) return;
    char *data = malloc(length + 1);
    CHECK(data);
    if (data) {
        size_t count = fread(data, 1, length + 1, fp);
        CHECK(count == length && feof(fp) && !ferror(fp));
        if (count == length) CHECK(!memcmp(data, expected, count));
        free(data);
    }
    CHECK(fclose(fp) == 0);
}

static void check_api(Arena *arena, const char *path) {
    SourceFile *sf = parse(arena, fixture);
    if (!sf) return;
    SwiftHeaderEmitOptions opts = {.module_name = "BridgeFixture"};
    SwiftHeaderEmitOptions invalid = {.module_name = ""};
    char *h = NULL;
    size_t n = 0;
    CHECK(!swift_header_emit_buf(NULL, &opts, &h, &n));
    CHECK(!swift_header_emit_buf(sf, NULL, &h, &n));
    CHECK(!swift_header_emit_buf(sf, &invalid, &h, &n));
    invalid.module_name = "Bad\nName";
    CHECK(!swift_header_emit_buf(sf, &invalid, &h, &n));
    CHECK(!swift_header_emit_buf(sf, &opts, NULL, &n));
    CHECK(!swift_header_emit_file(sf, &opts, NULL));
    CHECK(swift_header_emit_buf(sf, &opts, &h, &n));
    CHECK(h && n && strlen(h) == n);
    if (!h || strlen(h) != n) {
        free(h);
        return;
    }
    char *again = NULL;
    CHECK(swift_header_emit_buf(sf, &opts, &again, NULL));
    CHECK(again && !strcmp(again, h));
    free(again);
    if (path) check_output_file(sf, &opts, path, h, n);
    check_declarations(h);
    free(h);
}

static void check_strict(Arena *arena) {
    SourceFile *sf = parse(arena,
        "class PlainNode: NSObject {\n"
        "    @objc func exposed() {}\n"
        "    func unmarked() {}\n"
        "}\n"
        "class Subgroup: Group { func automaticallyVisible() {} }\n"
        "@objcMembers class Group: NSObject {\n"
        "    func inheritedExposure() {}\n"
        "    @nonobjc func omitted() {}\n"
        "}\n");
    if (!sf) return;
    SwiftHeaderEmitOptions opts = {.module_name = "Selection", .strict_objc_members = true};
    char *h = NULL;
    CHECK(swift_header_emit_buf(sf, &opts, &h, NULL));
    CHECK(h && strstr(h, "exposed") && strstr(h, "inheritedExposure"));
    CHECK(h && strstr(h, "automaticallyVisible"));
    CHECK(h && !strstr(h, "unmarked") && !strstr(h, "omitted"));
    free(h);
}

static void check_dependency_errors(Arena *arena) {
    SwiftHeaderEmitOptions opts = {.module_name = "Graph"};
    const char *cycles[] = {
        "@objc class First: Second {}\n@objc class Second: First {}\n",
        "@objc protocol One: Two {}\n@objc protocol Two: One {}\n"
    };
    for (size_t i = 0; i < sizeof(cycles) / sizeof(*cycles); ++i) {
        SourceFile *sf = parse(arena, cycles[i]);
        if (!sf) continue;
        char sentinel, *out = &sentinel;
        size_t len = 42;
        CHECK(!swift_header_emit_buf(sf, &opts, &out, &len));
        CHECK(!out && len == 0);
        if (out != &sentinel) free(out);
    }
    SourceFile empty = {0};
    char *out = NULL;
    size_t length = 0;
    CHECK(swift_header_emit_buf(&empty, &opts, &out, &length));
    CHECK(out && strlen(out) == length && strstr(out, "GRAPH_SWIFT_H"));
    free(out);
}

int main(int argc, char **argv) {
    if (argc > 2) {
        fprintf(stderr, "usage: %s [output-header]\n", argv[0]);
        return 2;
    }
    Arena arena;
    arena_init(&arena, 4096);
    check_api(&arena, argc == 2 ? argv[1] : NULL);
    check_strict(&arena);
    check_dependency_errors(&arena);
    arena_free(&arena);
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
