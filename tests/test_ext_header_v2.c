#include "../compiler/parser.h"
#include "../compiler/swift_header_emit.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "header test line %d: %s\n", __LINE__, #c); \
    exit(1); \
} } while (0)

/* --emit DIR writes the Swift implementation, generated header and a separate
 * client. Compile the client with -DBRIDGE_REFERENCE for Reference.h. */
static const char source[] =
    "import Foundation\n"
    "\n"
    "@objc(BRMode) public enum Mode: Int {\n"
    "    case idle = -2\n"
    "    case running\n"
    "    @objc(BRDone) case finished = 7\n"
    "}\n"
    "\n"
    "@objc(BRListener) public protocol Listener: AnyObject {\n"
    "    @objc(acceptValue:forItem:) func accept(_ n: Int, for item: Item)\n"
    "    @objc optional func changed(_ mode: Mode)\n"
    "}\n"
    "\n"
    "enum CheckFailure: Error { case rejected }\n"
    "public typealias Callback = (String, URL?) -> String?\n"
    "\n"
    "@objc(BRItem) @objcMembers public final class Item: NSObject {\n"
    "    public let name: String\n"
    "    public var title: String?\n"
    "    public weak var delegate: Listener?\n"
    "    @IBOutlet public weak var outlet: NSObject!\n"
    "    @IBOutlet public var connected: [NSObject]!\n"
    "    public var callback: Callback?\n"
    "    public var mode: Mode = .idle\n"
    "    public private(set) var count: Int = 0\n"
    "    public var groups: [String: [String]] = [:]\n"
    "    public var peers: [Item] = []\n"
    "    public var table: [String: [Item]] = [:]\n"
    "    public var scores: [Int] = []\n"
    "    public var info: [String: Any] = [:]\n"
    "    public var listeners: [any Listener] = []\n"
    "    public var points: [CGPoint] = []\n"
    "    public var ratios: [Int: Double] = [:]\n"
    "\n"
    "    public init(name: String) {\n"
    "        self.name = name\n"
    "        super.init()\n"
    "    }\n"
    "\n"
    "    @IBAction public func tap(_ sender: Any?) {\n"
    "        count += 1\n"
    "        delegate?.accept(count, for: self)\n"
    "        title = callback?(name, nil)\n"
    "    }\n"
    "\n"
    "    @objc(mergeName:withSuffix:) public func merge(_ prefix: String, suffix: String) -> String {\n"
    "        return prefix + name + suffix\n"
    "    }\n"
    "\n"
    "    public func check(_ value: Int) throws {\n"
    "        if value < 0 { throw CheckFailure.rejected }\n"
    "    }\n"
    "    public func resolve(_ value: String) throws -> String {\n"
    "        if value.isEmpty { throw CheckFailure.rejected }\n"
    "        return value + name\n"
    "    }\n"
    "    public func score(_ value: Int) async -> Int {\n"
    "        return value + 1\n"
    "    }\n"
    "    public func fetch(_ value: String) async throws -> String {\n"
    "        return try resolve(value)\n"
    "    }\n"
    "    public func clear() async {}\n"
    "    @objc(loadByKey:reply:) public func load(key: String) async throws -> (String, Int) {\n"
    "        return (try resolve(key), key.count)\n"
    "    }\n"
    "    public func find(_ value: Int) async -> String? { return nil }\n"
    "    public func refresh() async throws {}\n"
    "    public func consume(_ value: String, handler: @escaping (String) -> Void) throws {\n"
    "        handler(try resolve(value))\n"
    "    }\n"
    "    @objc(initWithToken:) public convenience init?(token: String) {\n"
    "        if token.isEmpty { return nil }\n"
    "        self.init(name: token)\n"
    "    }\n"
    "    public var current: Bool {\n"
    "        @objc(isCurrent) get { return mode == .running }\n"
    "        @objc(setCurrent:) set { mode = newValue ? .running : .idle }\n"
    "    }\n"
    "    public static func answer() -> Int { return 42 }\n"
    "    public func hiddenGeneric<T>(_ value: T) {}\n"
    "    @nonobjc public func localOnly() {}\n"
    "}\n"
    "\n"
    "@objcMembers public final class Tracker: NSObject, Listener {\n"
    "    public private(set) var last: Int = 0\n"
    "    public override init() { super.init() }\n"
    "    public func accept(_ n: Int, for item: Item) { last = n }\n"
    "}\n"
    "\n"
    "@objc public extension Item {\n"
    "    func displayName() -> String { return name }\n"
    "}\n";

static const char client_async[] =
    "#import <Foundation/Foundation.h>\n"
    "#ifdef BRIDGE_REFERENCE\n"
    "#import \"Reference.h\"\n"
    "#else\n"
    "#import \"Bridge-Swift.h\"\n"
    "#endif\n"
    "#include <stdio.h>\n"
    "#define REQUIRE(c) do { if (!(c)) { fprintf(stderr, \"line %d %s\\n\", __LINE__, #c); abort(); } } while (0)\n"
    "\n"
    "static void checkAsync(BRItem *item) {\n"
    "    dispatch_group_t done = dispatch_group_create();\n"
    "    dispatch_group_enter(done);\n"
    "    [item score:41 completionHandler:^(NSInteger value) {\n"
    "        REQUIRE(value == 42);\n"
    "        dispatch_group_leave(done);\n"
    "    }];\n"
    "    dispatch_group_enter(done);\n"
    "    [item fetch:@\"+\" completionHandler:^(NSString *s, NSError *error) {\n"
    "        REQUIRE(!error && [s isEqual:@\"+Hi\"]);\n"
    "        dispatch_group_leave(done);\n"
    "    }];\n"
    "    dispatch_group_enter(done);\n"
    "    [item fetch:@\"\" completionHandler:^(NSString *s, NSError *error) {\n"
    "        REQUIRE(!s && error);\n"
    "        dispatch_group_leave(done);\n"
    "    }];\n"
    "    dispatch_group_enter(done);\n"
    "    [item clearWithCompletionHandler:^{\n"
    "        dispatch_group_leave(done);\n"
    "    }];\n"
    "    dispatch_group_enter(done);\n"
    "    [item loadByKey:@\"++\" reply:^(NSString *s, NSInteger n, NSError *error) {\n"
    "        REQUIRE(!error && n == 2 && [s isEqual:@\"++Hi\"]);\n"
    "        dispatch_group_leave(done);\n"
    "    }];\n"
    "    dispatch_group_enter(done);\n"
    "    [item find:0 completionHandler:^(NSString *s) {\n"
    "        REQUIRE(!s);\n"
    "        dispatch_group_leave(done);\n"
    "    }];\n"
    "    dispatch_group_enter(done);\n"
    "    [item refreshWithCompletionHandler:^(NSError *error) {\n"
    "        REQUIRE(!error);\n"
    "        dispatch_group_leave(done);\n"
    "    }];\n"
    "    REQUIRE(!dispatch_group_wait(done, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC)));\n"
    "}\n"
    "\n";

static const char client_main[] =
    "int main(void) {\n"
    "    @autoreleasepool {\n"
    "        BRItem *item = [[BRItem alloc] initWithName:@\"Hi\"];\n"
    "        Tracker *tracker = [[Tracker alloc] init];\n"
    "        REQUIRE([tracker conformsToProtocol:@protocol(BRListener)]);\n"
    "        REQUIRE(![tracker respondsToSelector:@selector(changed:)]);\n"
    "        REQUIRE(!item.title && item.mode == BRModeIdle && BRModeRunning == -1);\n"
    "        item.current = YES;\n"
    "        REQUIRE(item.isCurrent && item.mode == BRModeRunning);\n"
    "        item.mode = BRDone;\n"
    "        REQUIRE(item.mode == 7 && BRItem.answer == 42);\n"
    "        REQUIRE([[item displayName] isEqual:@\"Hi\"]);\n"
    "        REQUIRE([[item mergeName:@\"<\" withSuffix:@\">\"] isEqual:@\"<Hi>\"]);\n"
    "        @autoreleasepool {\n"
    "            NSObject *owner = [[NSObject alloc] init];\n"
    "            item.outlet = owner;\n"
    "            REQUIRE(item.outlet == owner);\n"
    "        }\n"
    "        REQUIRE(!item.outlet);\n"
    "        item.outlet = tracker;\n"
    "        item.connected = @[tracker];\n"
    "        REQUIRE(item.connected.firstObject == tracker);\n"
    "        item.delegate = tracker;\n"
    "        item.callback = ^NSString *(NSString *s, NSURL *url) {\n"
    "            REQUIRE(!url);\n"
    "            return [s uppercaseString];\n"
    "        };\n"
    "        [item tap:nil];\n"
    "        REQUIRE(item.outlet == tracker && item.count == 1 && tracker.last == 1);\n"
    "        REQUIRE([item.title isEqual:@\"HI\"]);\n"
    "        item.callback = nil;\n"
    "        [item.delegate acceptValue:8 forItem:item];\n"
    "        REQUIRE(tracker.last == 8);\n"
    "        REQUIRE(![[BRItem alloc] initWithToken:@\"\"]);\n"
    "        BRItem *peer = [[BRItem alloc] initWithToken:@\"Peer\"];\n"
    "        item.groups = @{@\"list\": @[@\"a\"]};\n"
    "        item.peers = @[peer];\n"
    "        item.table = @{@\"list\": item.peers};\n"
    "        item.scores = @[@42];\n"
    "        item.listeners = @[tracker];\n"
    "        item.info = @{@\"item\": peer};\n"
    "        item.points = @[[NSValue valueWithPoint:NSMakePoint(2, 3)]];\n"
    "        item.ratios = @{@1: @1.5};\n"
    "        REQUIRE(item.groups[@\"list\"].firstObject.length == 1);\n"
    "        REQUIRE([item.table[@\"list\"].firstObject.name isEqual:@\"Peer\"]);\n"
    "        REQUIRE(item.scores.firstObject.integerValue == 42);\n"
    "        REQUIRE(item.listeners.firstObject == tracker && item.info[@\"item\"] == peer);\n"
    "        REQUIRE(item.points.firstObject.pointValue.y == 3 && item.ratios[@1].doubleValue == 1.5);\n"
    "        NSError *error = nil;\n"
    "        REQUIRE([item check:1 error:&error] && !error);\n"
    "        REQUIRE(![item check:-1 error:&error] && error);\n"
    "        error = nil;\n"
    "        REQUIRE([[item resolve:@\"!\" error:&error] isEqual:@\"!Hi\"] && !error);\n"
    "        REQUIRE(![item resolve:@\"\" error:&error] && error);\n"
    "        error = nil;\n"
    "        __block BOOL called = NO;\n"
    "        REQUIRE([item consume:@\"*\" error:&error handler:^(NSString *s) {\n"
    "            called = [s isEqual:@\"*Hi\"];\n"
    "        }]);\n"
    "        REQUIRE(called && !error);\n"
    "        checkAsync(item);\n"
    "    }\n"
    "    puts(\"bridge client passed\");\n"
    "    return 0;\n"
    "}\n";

static const SwiftHeaderEmitOptions options = {
    .module_name = "Bridge", .strict_objc_members = true, .public_only = true
};

static SourceFile *parse(Arena *arena, const char *text) {
    ParseResult result = {0};
    SourceFile *sf = parse_source_file(arena, text, (uint32_t)strlen(text), &result);
    if (!result.ok)
        fprintf(stderr, "parse failed (%u) %s\n", result.error_count,
                result.first_error.msg ? result.first_error.msg : "no details");
    CHECK(sf && result.ok);
    return sf;
}

static void write_text(const char *name, const char *data) {
    FILE *fp = fopen(name, "wb");
    CHECK(fp && fputs(data, fp) >= 0 && !fclose(fp));
}

static void emit(const char *dir, const SourceFile *sf, const char *header, size_t n) {
    CHECK(!mkdir(dir, 0700) || errno == EEXIST);
    CHECK(!chdir(dir));
    write_text("Bridge.swift", source);
    FILE *objc = fopen("Client.m", "wb");
    CHECK(objc && fputs(client_async, objc) >= 0 && fputs(client_main, objc) >= 0 && !fclose(objc));
    CHECK(swift_header_emit_file(sf, &options, "Bridge-Swift.h"));
    FILE *fp = fopen("Bridge-Swift.h", "rb");
    char *file = malloc(n);
    CHECK(fp && file && fread(file, 1, n, fp) == n && !memcmp(file, header, n));
    CHECK(fgetc(fp) == EOF && !ferror(fp) && !fclose(fp));
    free(file);
}

static void compact(char *header) {
    char *out = header;
    for (; *header; ++header)
        if (!isspace((unsigned char)*header)) *out++ = *header;
    *out = '\0';
}

static void expect(const char *header, const char *const *tokens) {
    unsigned missing = 0;
    for (size_t i = 0; tokens[i]; ++i) {
        if (!strstr(header, tokens[i])) {
            fprintf(stderr, "missing declaration %s\n", tokens[i]);
            ++missing;
        }
    }
    CHECK(!missing);
}

static void check_surface(char *header) {
    compact(header);
    static const char *const wanted[] = {
        "#ifndefBRIDGE_SWIFT_H", "SWIFT_PROTOCOL_NAMED(\"Listener\")", "@protocolBRListener",
        "SWIFT_CLASS_NAMED(\"Item\")", "@interfaceBRItem:NSObject",
        "SWIFT_CLASS(\"_TtC6Bridge7Tracker\")", "@interfaceTracker:NSObject<BRListener>",
        "SWIFT_ENUM_NAMED(NSInteger,BRMode,\"Mode\",closed)",
        "BRModeIdle=-2", "BRModeRunning=-1", "BRDone", "OBJC_DESIGNATED_INITIALIZER",
        "@interfaceBRItem(SWIFT_EXTENSION(Bridge))", "-(NSString*_Nonnull)displayName",
        "-(void)acceptValue:(NSInteger)nforItem:(BRItem*_Nonnull)item",
        "@optional-(void)changed:", "NSString*_Nonnullname;", "NSString*_Nullabletitle;",
        "weak)id<BRListener>_Nullabledelegate;", "weak)IBOutletNSObject*_Null_unspecifiedoutlet;",
        "copy)IBOutletCollection(NSObject)NSArray<NSObject*>*_Null_unspecifiedconnected;",
        "NSString*_Nullable(^_Nullablecallback)(NSString*_Nonnull,NSURL*_Nullable);",
        "readonly)NSIntegercount;", "getter=isCurrent", "BOOLcurrent;",
        "NSDictionary<NSString*,NSArray<NSString*>*>*_Nonnullgroups;",
        "NSArray<BRItem*>*_Nonnullpeers;", "NSDictionary<NSString*,NSArray<BRItem*>*>*_Nonnulltable;",
        "NSArray<NSNumber*>*_Nonnullscores;", "NSDictionary<NSString*,id>*_Nonnullinfo;",
        "NSArray<id<BRListener>>*_Nonnulllisteners;", "NSArray<NSValue*>*_Nonnullpoints;",
        "NSDictionary<NSNumber*,NSNumber*>*_Nonnullratios;",
        "initWithName:(NSString*_Nonnull)name", "(nullableinstancetype)initWithToken:(NSString*_Nonnull)token",
        "-(IBAction)tap:(id_Nullable)sender",
        "-(NSString*_Nonnull)mergeName:(NSString*_Nonnull)prefixwithSuffix:(NSString*_Nonnull)suffix",
        "-(BOOL)check:(NSInteger)valueerror:(NSError*_Nullable*_Nullable)error",
        "-(NSString*_Nullable)resolve:(NSString*_Nonnull)valueerror:(NSError*_Nullable*_Nullable)error",
        "-(BOOL)consume:(NSString*_Nonnull)valueerror:(NSError*_Nullable*_Nullable)error"
        "handler:(void(^_Nonnull)(NSString*_Nonnull))handler",
        "-(void)score:(NSInteger)valuecompletionHandler:(void(^_Nonnull)(NSInteger))",
        "-(void)fetch:(NSString*_Nonnull)valuecompletionHandler:"
        "(void(^_Nonnull)(NSString*_Nullable,NSError*_Nullable))",
        "-(void)clearWithCompletionHandler:(void(^_Nonnull)(void))",
        "-(void)loadByKey:(NSString*_Nonnull)keyreply:"
        "(void(^_Nonnull)(NSString*_Nullable,NSInteger,NSError*_Nullable))",
        "-(void)find:(NSInteger)valuecompletionHandler:(void(^_Nonnull)(NSString*_Nullable))",
        "-(void)refreshWithCompletionHandler:(void(^_Nonnull)(NSError*_Nullable))", NULL
    };
    expect(header, wanted);
    CHECK(strstr(header, "SWIFT_ENUM_FWD_DECL(NSInteger,BRMode)"));
    CHECK(strstr(header, "BRDoneSWIFT_COMPILE_NAME(\"finished\")=7"));
    CHECK(!strstr(header, "localOnly") && !strstr(header, "hiddenGeneric"));
    CHECK(!strstr(header, "CheckFailure") && !strstr(header, "@interfaceItem:"));
}

static const char widgets_source[] =
    "import UIKit\n"
    "\n"
    "@available(iOS 15.0, tvOS 16.0, macCatalyst 15.0, *)\n"
    "@MainActor @objc(BRPanel) @objcMembers public class Panel: UIView {\n"
    "    @IBOutlet public weak var titleLabel: UILabel!\n"
    "    @IBOutlet public var choices: [UIButton]!\n"
    "    @IBAction public func apply(_ sender: UIButton) {}\n"
    "    @IBAction public func present(_ sender: UIButton, forEvent event: UIEvent) {}\n"
    "}\n"
    "\n"
    "@MainActor @objc(BRHost) public class Host: UIViewController {\n"
    "    @available(iOS, introduced: 16.0, deprecated: 27.0, message: \"Use reload\")\n"
    "    @available(tvOS, unavailable)\n"
    "    @objc public func refresh() {}\n"
    "    @available(iOS 17.0, visionOS 1.0, *)\n"
    "    @objc public func reload() {}\n"
    "}\n";

static void check_widgets(Arena *arena, bool write_files) {
    SourceFile *sf = parse(arena, widgets_source);
    SwiftHeaderEmitOptions opts = options;
    opts.module_name = "Widgets";
    char *h = NULL;
    CHECK(swift_header_emit_buf(sf, &opts, &h, NULL));
    if (write_files) {
        write_text("Widgets.swift", widgets_source);
        CHECK(swift_header_emit_file(sf, &opts, "Widgets-Swift.h"));
    }
    compact(h);
    static const char *const wanted[] = {
        "#import<UIKit/UIKit.h>", "@interfaceBRPanel:UIView", "@interfaceBRHost:UIViewController",
        "weak)IBOutletUILabel*_Null_unspecifiedtitleLabel;",
        "copy)IBOutletCollection(UIButton)NSArray<UIButton*>*_Null_unspecifiedchoices;",
        "-(IBAction)apply:(UIButton*_Nonnull)sender;",
        "-(IBAction)present:(UIButton*_Nonnull)senderforEvent:(UIEvent*_Nonnull)event;",
        "-(nonnullinstancetype)initWithFrame:(CGRect)frameOBJC_DESIGNATED_INITIALIZER;",
        "-(nonnullinstancetype)initWithNibName:(NSString*_Nullable)nibNameOrNil"
        "bundle:(NSBundle*_Nullable)nibBundleOrNilOBJC_DESIGNATED_INITIALIZER;",
        "SWIFT_AVAILABILITY(ios,introduced=15.0)", "SWIFT_AVAILABILITY(tvos,introduced=16.0)",
        "SWIFT_AVAILABILITY(maccatalyst,introduced=15.0)", "SWIFT_AVAILABILITY(tvos,unavailable)",
        "SWIFT_AVAILABILITY(ios,introduced=16.0,deprecated=27.0,message=\"Usereload\")",
        "SWIFT_AVAILABILITY(visionos,introduced=1.0)", "SWIFT_AVAILABILITY(ios,introduced=17.0)", NULL
    };
    expect(h, wanted);
    const char *coder = "-(nullableinstancetype)initWithCoder:(NSCoder*_Nonnull)coder"
                        "OBJC_DESIGNATED_INITIALIZER;";
    for (const char *p = h; (p = strstr(p, "@interfaceBR")); ++p) {
        const char *method = strstr(p, coder), *end = strstr(p, "@end");
        CHECK(method && end && method < end);
    }
    free(h);
}

static const char aliases_source[] =
    "import Foundation\n"
    "@objc(PA) public protocol A: AnyObject {}\n"
    "@objc(PB) public protocol B: AnyObject {}\n"
    "@objc(PC) public protocol C: AnyObject {}\n"
    "@objc(Day) public class Date: NSObject {}\n"
    "public typealias AB = A & B\n"
    "public typealias Reply<T> = (T) -> Void\n"
    "public typealias Pair<T> = (T, T)\n"
    "public typealias Opt<T> = T?\n"
    "public typealias Alias<T> = T\n"
    "@objcMembers public class Audit: NSObject {\n"
    "    public var combined: (any AB & C)? { nil }\n"
    "    public var group: (any AB)? { nil }\n"
    "    public var day: Date? { nil }\n"
    "    public var dates: [Date] { [] }\n"
    "    public var time: Foundation.Date? { nil }\n"
    "    public var aliases: [Alias<Any>] { [] }\n"
    "    public var session: (any URLSessionDelegate)? { nil }\n"
    "    public func send(_ n: Int, completion: @escaping Reply<String>) throws {}\n"
    "    public func recover() async -> Pair<String> { (\"\", \"\") }\n"
    "    public func load() throws -> Opt<String> { nil }\n"
    "    public func sum() throws -> Alias<Int> { 1 }\n"
    "    public func setPair(_ pair: Pair<Int>) {}\n"
    "    public func acceptVoid(_ value: Void?) {}\n"
    "    public var optionalVoid: Void? { nil }\n"
    "}\n";

static void check_aliases(Arena *arena, bool write_files) {
    SourceFile *sf = parse(arena, aliases_source);
    SwiftHeaderEmitOptions opts = options;
    opts.module_name = "Inspection";
    char *h = NULL;
    CHECK(swift_header_emit_buf(sf, &opts, &h, NULL));
    if (write_files) {
        write_text("Inspection.swift", aliases_source);
        CHECK(swift_header_emit_file(sf, &opts, "Inspection-Swift.h"));
    }
    compact(h);
    static const char *const wanted[] = {
        "SWIFT_CLASS(\"_TtC10Inspection5Audit\")", "@interfaceDay:NSObject",
        "id<PA,PB,PC>_Nullablecombined;", "id<PA,PB>_Nullablegroup;",
        "Day*_Nullableday;", "NSArray<Day*>*_Nonnulldates;", "NSDate*_Nullabletime;",
        "NSArray*_Nonnullaliases;", "id<NSURLSessionDelegate>_Nullablesession;",
        "-(BOOL)send:(NSInteger)nerror:(NSError*_Nullable*_Nullable)error"
        "completion:(void(^_Nonnull)(NSString*_Nonnull))completion;",
        "-(void)recoverWithCompletionHandler:(void(^_Nonnull)"
        "(NSString*_Nonnull,NSString*_Nonnull))completionHandler;", NULL
    };
    expect(h, wanted);
    CHECK(!strstr(h, ")load") && !strstr(h, ")sum") && !strstr(h, "setPair:"));
    CHECK(!strstr(h, "acceptVoid:") && !strstr(h, "optionalVoid"));
    free(h);
}

static const char api_source[] =
    "import Foundation\n"
    "\n"
    "@objcMembers internal final class Hidden: NSObject {\n"
    "    func moduleOnly() {}\n"
    "}\n"
    "@objcMembers public class Visible: NSObject {\n"
    "    public internal(set) var version: Int = 1\n"
    "    internal func internalMethod() {}\n"
    "    private func privateMethod() {}\n"
    "    @nonobjc public func swiftMethod() {}\n"
    "    public func publicMethod() {}\n"
    "}\n"
    "extension Visible {\n"
    "    @objc func internalExtension() {}\n"
    "}\n"
    "public extension Visible {\n"
    "    @objc func publicExtension() {}\n"
    "}\n"
    "@objc public protocol Delegate {\n"
    "    func requiredCall()\n"
    "    @objc optional func notify()\n"
    "}\n"
    "@objc public enum Number: Int {\n"
    "    case first = 1\n"
    "}\n"
    "@objc @frozen public enum Fixed: UInt8 {\n"
    "    case small = 2, large\n"
    "}\n";

static void check_selection(Arena *arena) {
    SourceFile *sf = parse(arena, api_source);
    SwiftHeaderEmitOptions opts = options;
    opts.module_name = "Public";
    opts.library_evolution = true;
    char *h = NULL;
    CHECK(swift_header_emit_buf(sf, &opts, &h, NULL));
    compact(h);
    static const char *const wanted[] = {
        "SWIFT_ENUM(uint8_t,Fixed,closed)", "FixedSmall=2", "FixedLarge=3",
        "SWIFT_ENUM(NSInteger,Number,open)", "SWIFT_PROTOCOL(\"_TtP6Public8Delegate_\")",
        "-(void)requiredCall", "@optional-(void)notify", "@interfaceVisible:NSObject",
        "-(void)publicMethod", "-(void)publicExtension", "readonly)NSIntegerversion;", NULL
    };
    expect(h, wanted);
    CHECK(!strstr(h, "Hidden") && !strstr(h, "internalMethod") && !strstr(h, "internalExtension"));
    CHECK(!strstr(h, "privateMethod") && !strstr(h, "swiftMethod"));
    free(h);

    opts.public_only = false;
    opts.library_evolution = false;
    CHECK(swift_header_emit_buf(sf, &opts, &h, NULL));
    compact(h);
    CHECK(strstr(h, "SWIFT_ENUM(NSInteger,Number,closed)"));
    CHECK(strstr(h, "@interfaceHidden:NSObject") && strstr(h, "-(void)moduleOnly"));
    CHECK(strstr(h, "internalMethod") && strstr(h, "internalExtension"));
    CHECK(!strstr(h, "privateMethod") && !strstr(h, "swiftMethod"));
    free(h);

    opts.module_name = "bad\nmodule";
    char marker;
    h = &marker;
    size_t n = 99;
    CHECK(!swift_header_emit_buf(sf, &opts, &h, &n));
    CHECK(!h && n == 0);
    CHECK(!swift_header_emit_file(sf, &options, NULL));
    sf = parse(arena, "@objc public protocol Child: Parent {}\n"
                      "@objc public protocol Parent: Child {}\n");
    h = &marker;
    n = 99;
    CHECK(!swift_header_emit_buf(sf, &options, &h, &n));
    CHECK(!h && n == 0);
}

static const char inheritance_source[] =
    "import Foundation\n"
    "@available(macOS 12, iOS 13, tvOS 13, watchOS 7, visionOS 1, macCatalyst 14, *)\n"
    "@objcMembers public class Notice: NSObject {\n"
    " @available(*,deprecated,renamed:\"go(to:)\")\n"
    " public func old(_ x: Int) {}\n"
    " public func go(to x: Int) {}\n"
    " @available(macOS,deprecated,message:\"old\")\n"
    " public func oldMac() {}\n"
    "}\n"
    "private class UIBuffer {}\n"
    "public typealias AliasBase = RootClass\n"
    "public typealias AliasListener = Listener\n"
    "@objc(NativeChild) public class Child: AliasBase, AliasListener {\n"
    " public func ping(_ object: NSObject) {}\n"
    "}\n"
    "@objc(Receiver) public protocol Listener: NSObjectProtocol {\n"
    " @objc(receive:) func ping(_ object: NSObject)\n"
    "}\n"
    "@objcMembers @objc(NativeRoot) public class RootClass: NSObject {\n"
    " public init(text: String) { super.init() }\n"
    " public var count: Int = 0\n"
    " @available(*, unavailable, renamed:\"readCount()\", message:\"use new, safe path\")\n"
    " public func oldCount() -> Int { 0 }\n"
    " private var hidden: UIBuffer?\n"
    "}\n"
    "public extension AliasBase {\n"
    " @objc func readCount() -> Int { count }\n"
    "}\n"
    "@objc public final class Detached: NSObject {\n"
    " @objc public func exposed() {}\n"
    " public func hidden() {}\n"
    "}\n"
    "@objcMembers public class Renamed: NSObject {\n"
    " public init(blank: Void) { super.init() }\n"
    " public func notAParameter(_ value: Void) {}\n"
    " public var empty: Void { () }\n"
    "}\n";

static void check_inheritance(Arena *arena, bool write_files) {
    SourceFile *sf = parse(arena, inheritance_source);
    SwiftHeaderEmitOptions opts = options;
    opts.module_name = "Advanced";
    char *h = NULL;
    CHECK(swift_header_emit_buf(sf, &opts, &h, NULL));
    if (write_files) {
        write_text("Advanced.swift", inheritance_source);
        CHECK(swift_header_emit_file(sf, &opts, "Advanced-Swift.h"));
    }
    compact(h);
    static const char *const wanted[] = {
        "@protocolReceiver<NSObject>", "@interfaceNativeRoot:NSObject",
        "@interfaceNativeChild:NativeRoot<Receiver>", "@interfaceNativeRoot(SWIFT_EXTENSION(Advanced))",
        "-(NSInteger)readCountSWIFT_WARN_UNUSED_RESULT;",
        "SWIFT_UNAVAILABLE_MSG(\"'oldCount'hasbeenrenamedto'readCount':usenew,safepath\")",
        "SWIFT_AVAILABILITY(maccatalyst,introduced=14)SWIFT_AVAILABILITY(visionos,introduced=1)",
        "SWIFT_AVAILABILITY(ios,introduced=13)SWIFT_AVAILABILITY(macos,introduced=12)",
        "SWIFT_AVAILABILITY(macos,deprecated=0.0.1,message=\"old\")",
        "SWIFT_DEPRECATED_MSG(\"\",\"goTo:\")", "-(void)exposed;",
        "-(nonnullinstancetype)initWithBlankOBJC_DESIGNATED_INITIALIZER;",
        "-(nonnullinstancetype)initSWIFT_UNAVAILABLE;",
        "+(nonnullinstancetype)newSWIFT_UNAVAILABLE_MSG(\"-initisunavailable\");", NULL
    };
    expect(h, wanted);
    const char *base = strstr(h, "@interfaceNativeRoot:");
    const char *child = strstr(h, "@interfaceNativeChild:");
    const char *end = strstr(child, "@end");
    const char *method = strstr(child, "-(void)receive:(NSObject*_Nonnull)object;");
    const char *init = strstr(child, "initWithText:(NSString*_Nonnull)textOBJC_DESIGNATED_INITIALIZER;");
    CHECK(base < child && end && method && method < end && init && init < end);
    CHECK(!strstr(h, "hidden") && !strstr(h, "notAParameter") && !strstr(h, "empty;"));
    CHECK(!strstr(h, "#import<UIKit/") && !strstr(h, "UIBuffer"));
    free(h);

    static const char *const invalid[] = {
        "@objc public enum Signed: Int8 { case first = -129 }\n",
        "@objc public enum Unsigned: UInt16 { case first = -1 }\n",
        "@objc public enum Overflow: UInt8 { case last = 255, next }\n",
        "@objc public enum Payload: Int { case invalid(Int) }\n",
        "@objc public enum Wrong: String { case label }\n",
        "@objc public enum Big: UInt64 { case last = 18446744073709551615, next }\n",
        NULL
    };
    for (size_t i = 0; invalid[i]; ++i) {
        size_t n = 42;
        char marker;
        h = &marker;
        CHECK(!swift_header_emit_buf(parse(arena, invalid[i]), &opts, &h, &n));
        CHECK(!h && !n);
    }
}

int main(int argc, char **argv) {
    if (argc != 1 && (argc != 3 || strcmp(argv[1], "--emit"))) {
        fprintf(stderr, "usage: %s [--emit DIR]\n", argv[0]);
        return 2;
    }
    Arena arena;
    arena_init(&arena, 4096);
    SourceFile *sf = parse(&arena, source);
    char *header = NULL, *again = NULL;
    size_t n = 0;
    CHECK(swift_header_emit_buf(sf, &options, &header, &n));
    CHECK(header && n && strlen(header) == n);
    CHECK(swift_header_emit_buf(sf, &options, &again, NULL));
    CHECK(again && !strcmp(header, again));
    free(again);
    if (argc == 3) emit(argv[2], sf, header, n);
    check_widgets(&arena, argc == 3);
    check_aliases(&arena, argc == 3);
    check_selection(&arena);
    check_inheritance(&arena, argc == 3);
    arena_free(&arena);
    check_surface(header);
    free(header);
    puts("header checks passed");
    return 0;
}
