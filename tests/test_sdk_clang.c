/* test_sdk_clang.c: extracting (sdk/extract_clang.c) and loading (sdk/build_clang.c) of header modules.
 * usage: test_sdk_clang                              small inputs, written to a temporary directory
 *        test_sdk_clang --work <dir> [module ...]    extracted data: all modules of the directory */
#include "../sdk/sdk_build.h"
#include "../compiler/parser.h"

#include <dirent.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int checks, failures;

static bool check(bool ok, const char *what, int line) {
    checks++;
    if (!ok) { failures++; printf("FAIL line %d: %s\n", line, what); }
    return ok;
}
#define CHECK(e) check((e), #e, __LINE__)

/* ---- Small inputs ---- */

static const char interface_text[] =
    "import Foundation\n"
    "import Kit.Views\n"
    "\n"
    "/// A view.\n"
    "@available(iOS 2.0, *)\n"
    "@Swift.MainActor open class KView : Foundation.NSObject, Foundation.NSCoding {\n"
    "\n"
    "    public init(frame: CoreFoundation.CGRect)\n"
    "\n"
    "    public convenience init(name: Swift.String)\n"
    "\n"
    "    public /*not inherited*/ init(name: Swift.Int)\n"
    "\n"
    "    @available(iOS, introduced: 3.0, deprecated: 9.0, message: \"Use (this\")\n"
    "    open var tag: Swift.Int\n"
    "\n"
    "    @available(iOS, introduced: 3.0, deprecated: 100000, message: \"some day\")\n"
    "    nonisolated open class var shared: Kit.KView { get }\n"
    "\n"
    "    open func convert(_ point: CoreFoundation.CGPoint, from view: Kit.KView?) -> CoreFoundation.CGPoint\n"
    "\n"
    "    open func convert(_ rect: CoreFoundation.CGRect, from view: Kit.KView?) -> CoreFoundation.CGRect\n"
    "\n"
    "    open func save(to url: Foundation.URL) throws\n"
    "\n"
    "    @available(iOS 5.0, *)\n"
    "    open func load(completionHandler: (@Sendable ((any Swift.Error)?) -> Swift.Void)? = nil)\n"
    "\n"
    "    @available(iOS 5.0, *)\n"
    "    open func load() async throws\n"
    "}\n"
    "\n"
    "extension Kit.KView {\n"
    "\n"
    "    @available(iOS 9.0, *)\n"
    "    public enum Mode : Swift.Int, @unchecked Swift.Sendable {\n"
    "\n"
    "        case fill = 0\n"
    "\n"
    "        case none = -1\n"
    "\n"
    "        public static var top: Kit.KView.Mode { get }\n"
    "    }\n"
    "\n"
    "    public struct Options : Swift.OptionSet, @unchecked Swift.Sendable {\n"
    "\n"
    "        public init(rawValue: Swift.UInt)\n"
    "\n"
    "        public static var left: Kit.KView.Options { get }\n"
    "    }\n"
    "\n"
    "    public typealias Body\n"
    "\n"
    "    public func overlayOnly()\n"
    "}\n"
    "\n"
    "extension Kit.KView {\n"
    "\n"
    "    public func alsoOverlay()\n"
    "}\n"
    "\n"
    "extension Foundation.NSString {\n"
    "\n"
    "    public struct Key : Swift.Hashable, Swift.Equatable, Swift.RawRepresentable, @unchecked Swift.Sendable {\n"
    "\n"
    "        public init(rawValue: Swift.String)\n"
    "    }\n"
    "}\n"
    "\n"
    "public struct KError : Foundation.CustomNSError, Swift.Hashable, Swift.Error {\n"
    "\n"
    "    public init(_nsError: Foundation.NSError)\n"
    "\n"
    "    public enum Code : Swift.Int, @unchecked Swift.Sendable, Swift.Equatable {\n"
    "\n"
    "        case bad = 1\n"
    "    }\n"
    "}\n"
    "\n"
    "public struct KSize {\n"
    "\n"
    "    public init()\n"
    "\n"
    "    public init(width: Swift.Int32)\n"
    "\n"
    "    public var width: Swift.Int32\n"
    "}\n"
    "\n"
    "@Swift.MainActor public protocol KDelegate : Foundation.NSObjectProtocol {\n"
    "\n"
    "    optional func viewDidLoad(_ view: Kit.KView)\n"
    "}\n"
    "\n"
    "open class KBox<Key, Item> : Foundation.NSObject where Key : AnyObject, Item : Kit.KView {\n"
    "\n"
    "    open func item(for key: Key) -> Item?\n"
    "}\n"
    "\n"
    "extension Kit.KBox {\n"
    "\n"
    "    open var count: Swift.Int { get }\n"
    "\n"
    "    public enum State : Swift.Int, @unchecked Swift.Sendable {\n"
    "    }\n"
    "}\n"
    "\n"
    "extension Foundation.NSOther {\n"
    "\n"
    "    open var weight: Swift.Int\n"
    "}\n"
    "\n"
    "public var K_LIMIT: Swift.Int32 { get }\n"
    "\n"
    "public var KMadeBad: Swift.Int { get }\n"
    "\n"
    "public func KMake(_ width: Swift.Int32) -> Kit.KSize\n"
    "\n"
    "public func KMystery()\n"
    "public struct KMatrix {\n"
    "    public var y: Swift.Float\n"
    "}\n"
    "\n"
    "/// This is an auto-generated wrapper for safer interop\n"
    "@available(iOS 14.0, *)\n"
    "public func KMake(_ width: Swift.Int32) -> UnsafeMutableRawBufferPointer\n"
    "\n"
    "public typealias KVector = Swift.SIMD2<Swift.Double>\n"
    "\n"
    "public struct KPair {\n"
    "\n"
    "    public init(a: Swift.Int32)\n"
    "\n"
    "    public var a: Swift.Int32\n"
    "}\n"
    "\n"
    "extension Kit.KPair {\n"
    "\n"
    "    public init(a: Swift.Int32)\n"
    "}\n"
    "\n"
    "public func KMake(_ width: Swift.Double) -> Kit.KSize\n"
    "\n"
    "public struct KSize {\n"
    "\n"
    "    public var width: Swift.Int32\n"
    "}\n";

static const char table_text[] =
    "#path\tkind\tstatic\tusr\tdeclaration\tmangled\torigin\tconformances\tgenerics\tmodule\tavailable\tinherits\tmode6\n"
    "KView\tclass\t0\tc:objc(cs)KView\t@MainActor class KView\t$sSo5KViewC\tclang\tc:objc(cs)NSObject c:objc(pl)NSCoding\t\tKi"
        "t\t\t\t\n"
    "KView.init(frame:)\tinit\t0\tc:objc(cs)KView(im)initWithFrame:\tinit(frame: CGRect)\t\tclang\t\t\tKit\t\t\t\n"
    "KView.init(name:)\tinit\t0\tc:objc(cs)KView(cm)viewWithNumber:\tinit(name: Int)\t\tclang\t\t\tKit\t\t\t\n"
    "KView.init(name:)\tinit\t0\tc:objc(cs)KView(im)initWithName:\tconvenience init(name: String)\t\tclang\t\t\tKit\t\t\t\n"
    "KView.tag\tvar\t0\tc:objc(cs)KView(py)tag\tvar tag: Int\t\tclang\t\t\tKit\t\t\t__tag\n"
    "KView.shared\tvar\t1\tc:objc(cs)KView(cpy)shared\tnonisolated class var shared: KView { get }\t\tclang\t\t\tKit\t\t\t\n"
    "KView.convert(_:from:)\tfunc\t0\tc:objc(cs)KView(im)convertPoint:fromView:\tfunc convert(_ point: CGPoint, from view: KVi"
        "ew?) -> CGPoint\t\tclang\t\t\tKit\t\t\t\n"
    "KView.convert(_:from:)\tfunc\t0\tc:objc(cs)KView(im)convertRect:fromView:\tfunc convert(_ rect: CGRect, from view: KView?"
        ") -> CGRect\t\tclang\t\t\tKit\t\t\t\n"
    "KView.save(to:)\tfunc\t0\tc:objc(cs)KView(im)saveToURL:error:\tfunc save(to url: URL) throws\t\tclang\t\t\tKit\t\t\t__save(to:)\n"
    "KView.load(completionHandler:)\tfunc\t0\tc:objc(cs)KView(im)loadWithCompletionHandler:\tfunc load(completionHandler: (@Se"
        "ndable ((any Error)?) -> Void)? = nil)\t\tclang\t\t\tKit\t\t\t\n"
    "KView.load()\tfunc\t0\tc:objc(cs)KView(im)loadWithCompletionHandler:\tfunc load() async throws\t\tclang\t\t\tKit\t\t\t?\n"
    "KView.Mode\tenum\t0\tc:@E@KViewMode\tenum Mode\t$sSo9KViewModeV\tclang\t\t\tKit\t\t\t\n"
    "KView.Mode.fill\tcase\t0\tc:@E@KViewMode@KViewModeFill\tcase fill\t\tclang\t\t\tKit\t\t\t\n"
    "KView.Mode.none\tcase\t0\tc:@E@KViewMode@KViewModeNone\tcase none\t\tclang\t\t\tKit\t\t\t\n"
    "KView.Mode.top\tvar\t1\tc:@E@KViewMode@KViewModeTop\tstatic var top: KView.Mode { get }\t\tclang\t\t\tKit\t\t\t\n"
    "KView.Mode.init(rawValue:)\tinit\t0\ts:So9KViewModeV8rawValueABSgSi_tcfc\tinit?(rawValue: Int)\t\timport\t\t\tKit\t\t\t\n"
    "KView.Mode.rawValue\tvar\t0\ts:So9KViewModeV8rawValueSivp\t\t\timport\t\t\tKit\t\t\t\n"
    "KView.Options\tstruct\t0\tc:@E@KViewOptions\tstruct Options\t$sSo12KViewOptionsV\tclang\t\t\tKit\t\t\t\n"
    "KView.Options.init(rawValue:)\tinit\t0\ts:So12KViewOptionsV8rawValueABSu_tcfc\tinit(rawValue:"
        " UInt)\t\timport\t\t\tKit\t\t\t\n"
    "KView.Options.left\tvar\t1\tc:@E@KViewOptions@KViewOptionsLeft\tstatic var left: KView.Options { get }\t\tclang\t\t\tKit"
        "\t\t\t\n"
    "KView.overlayOnly()\tfunc\t0\ts:So5KViewC3KitE11overlayOnlyyyF\tfunc overlayOnly()\t\tswift\t\t\tKit\t\t\t\n"
    "KView.Body\ttypealias\t0\ts:So5KViewC3KitE4Bodya\ttypealias Body = some KThing\t\tswift\t\t\tKit\t\t\t\n"
    "KView.alsoOverlay()\tfunc\t0\ts:So5KViewC3KitE11alsoOverlayyyF\tfunc alsoOverlay()\t\tswift\t\t\tKit\t\t\t\n"
    "NSString.Key\tstruct\t0\tc:Kit.h@T@KKey\tstruct Key\t$sSo4KKeya\tclang\t\t\tKit\t\t\t\n"
    "KError\tstruct\t0\ts:SC10KErrorCodeLeV\tstruct KError\t$sSC10KErrorCodeLeV\timport\t\t\tKit\t\t\t\n"
    "KError.Code\tenum\t0\tc:@E@KErrorCode\tenum Code\t$sSo10KErrorCodeV\tclang\t\t\tKit\t\t\t\n"
    "KError.Code.bad\tcase\t0\tc:@E@KErrorCode@KErrorBad\tcase bad\t\tclang\t\t\tKit\t\t\t\n"
    "KMatrix\tstruct\t0\tc:@S@KMatrix\tstruct KMatrix\t\tclang\t\t\tKit\t\t\t\n"
    "KMatrix.y\tvar\t0\tc:@S@KMatrix@y\tvar y: Float\t\tclang\t\t\tKit\t\t\t\n"
    "KSize\tstruct\t0\tc:@S@KSize\tstruct KSize\t$sSo5KSizeV\tclang\t\t\tKit\t\t\t\n"
    "KPair\tstruct\t0\tc:@S@KPair\tstruct KPair\t$sSo5KPairV\tclang\t\t\tKit\t\t\t\n"
    "KPair.a\tvar\t0\tc:@S@KPair@FI@a\tvar a: Int32\t\tclang\t\t\tKit\t\t\t\n"
    "KPair.init(a:)\tinit\t0\tc:@F@KPairMake\tinit(a: Int32)\t\tclang\t\t\tKit\t\t\t\n"
    "KPair.init(a:)\tinit\t0\ts:So5KPairV1aABs5Int32V_tcfc\tinit(a: Int32)\t\timport\t\t\tKit\t\t\t\n"
    "KSize.init()\tinit\t0\ts:So5KSizeVABycfc\tinit()\t\timport\t\t\tKit\t\t\t\n"
    "KSize.width\tvar\t0\tc:@S@KSize@FI@width\tvar width: Int32\t\tclang\t\t\tKit\t\t\t\n"
    "KDelegate\tprotocol\t0\tc:objc(pl)KDelegate\t@MainActor protocol KDelegate : NSObjectProtocol\t$sSo9KDelegateP\tclang"
        "\t\t\tKit\t\t\t\n"
    "KDelegate.viewDidLoad(_:)\tfunc\t0\tc:objc(pl)KDelegate(im)viewDidLoad:\toptional func viewDidLoad(_ view: KView)\t\tclan"
        "g\t\t\tKit\t\t\t\n"
    "K_LIMIT\tvar\t0\tc:Kit.h@123@macro@K_LIMIT\tvar K_LIMIT: Int32 { get }\t\tclang\t\t\tKit\t\t\t\n"
    "KMadeBad\tvar\t0\ts:So8KMadeBadSivp\tvar KMadeBad: Int { get }\t\timport\t\t\tKit\t\t\t\n"
    "KMake(_:)\tfunc\t0\tc:@F@KMake\tfunc KMake(_ width: Int32) -> KSize\t\tclang\t\t\tKit\t\t\t\n"
    "KBox\tclass\t0\tc:objc(cs)KBox\tclass KBox<Key, Item> where Key : AnyObject, Item : KView\t$sSo4KBoxC\tclang\t\tparam Key"
        " 0 0;param Item 0 1;superclass Item KView\tKit\t\t\t\n"
    "KBox.item(for:)\tfunc\t0\tc:objc(cs)KBox(im)itemForKey:\tfunc item(for key: Key) -> Item?\t\tclang\t\tparam Key 0 0;param"
        " Item 0 1;superclass Item KView\tKit\t\t\t\n"
    "KBox.count\tvar\t0\tc:objc(cs)KBox(py)count\tvar count: Int { get }\t\tclang\t\tparam Key 0 0;param Item 0 1;superclass I"
        "tem KView\tKit\t\t\t\n"
    "KBox.State\tenum\t0\tc:@E@KBoxState\tenum State\t$sSo9KBoxStateV\tclang\t\t\tKit\t\t\t\n"
    "NSOther.weight\tvar\t0\tc:objc(cs)NSOther(py)weight\tvar weight: Int\t\tclang\t\tparam T 0 0\tKit\t\t\t\n"
    "KSize.__scaled(by:)\tfunc\t0\tc:@F@KSizeScaledBy\tfunc __scaled(by factor: Double) -> KSize\t\tclang\t\t\tKit\tiOS, intro"
        "duced: 12.1\t\t\n"
    "KView.__update(_:)\tfunc\t0\tc:objc(cs)KView(im)update:\tfunc __update(_ hidden: __KHidden)\t\tclang\t\t\tKit\t\t\t\n"
    "KDelegate.__viewDidHide(_:)\tfunc\t0\tc:objc(pl)KDelegate(im)viewDidHide:\toptional func __viewDidHide(_ view: KView)"
        "\t\tclang\t\t\tKit\t\t\t\n"
    "NSString.__trim(_:)\tfunc\t0\tc:objc(cs)NSString(im)trim:\tfunc __trim(_ count: Int)\t\tclang\t\t\tFoundation\t\t\t\n"
    "__KHidden\tclass\t0\tc:objc(cs)KHidden\t@MainActor class __KHidden\t$sSo7KHiddenC\tclang\tc:objc(cs)KView c:objc(pl)NSCod"
        "ing\t\tKit\tiOS, introduced: 12.0\tKit.KView Foundation.NSCoding Swift.Copyable\t\n"
    "__KHidden.Kind\tenum\t0\tc:@E@KHiddenKind\tenum Kind\t$sSo11KHiddenKindV\tclang\ts:SY\t\tKit\t\tSwift.RawRepresentable\t\n"
    "__KHidden.Kind.init(rawValue:)\tinit\t0\ts:So11KHiddenKindV8rawValueABSgSi_tcfc\tinit?(rawValue: Int)\t\timport\t\t\tKit"
        "\t\t\t\n"
    "__KHidden.Kind.one\tcase\t0\tc:@E@KHiddenKind@KHiddenKindOne\tcase one\t\tclang\t\t\tKit\t\t\t\n"
    "__KHidden.Kind.rawValue\tvar\t0\ts:So11KHiddenKindV8rawValueSivp\t\t\timport\t\t\tKit\t\t\t\n"
    "__KHidden.make()\tfunc\t1\tc:objc(cs)KHidden(cm)make\tclass func make() -> __KHidden\t\tclang\t\t\tKit\t\t\t\n";

static const char facts_text[] =
    "#usr\tkind\tflags\tc_name\tselector\tsetter\tencoding\tsetter_encoding\tc_type\tsize\talign\toffset\tbits\t"
    "int_value\tfloat_value\tstr_value\tvalue_kind\terror_param\thandler_param\tstruct_fields\tc_body\tc_params\n"
    "c:objc(cs)KView(im)loadWithCompletionHandler:\t3\t64\t\tloadWithCompletionHandler:\t\tv24@0:8@?16"
        "\t\t\t\t\t\t\t\t\t\t\t\t0\t\t\t\n"
    "c:objc(cs)KView(im)saveToURL:error:\t3\t32\t\tsaveToURL:error:\t\tB32@0:8@16^@24\t\t\t\t\t\t\t\t\t\t\t1\t\t\t\t\n"
    "c:@E@KViewMode@KViewModeTop\t14\t0\tKViewModeTop\t\t\t\t\t\t\t\t\t\t-1\t\t\t1\t\t\t\t\t\n"
    "c:Kit.h@T@KVector\t16\t0\tKVector\t\t\t\t\t\t16\t16\t\t\t\t\t\t\t\t\t\t\t\n"
    "c:@S@KMatrix\t8\t0\tKMatrix\t\t\t{KMatrix=f{?=ff}}\t\t\t12\t4\t\t\t\t\t\t\t\t\t\t\t\n"
    "c:@S@KMatrix@FI@#1\t10\t0\t\t\t\t{?=ff}\t\t\t8\t4\t4\t\t\t\t\t\t\t\t\t\t\n"
    "c:@S@KMatrix@Sa\t8\t0\t\t\t\t{?=ff}\t\t\t8\t4\t\t\t\t\t\t\t\t\t\t\t\n"
    "c:@S@KMatrix@Sa@FI@y\t10\t0\ty\t\t\tf\t\t\t4\t4\t4\t\t\t\t\t\t\t\t\t\t\n"
    "c:@S@KSize\t8\t0\tKSize\t\t\t\t\t\t4\t4\t\t\t\t\t\t\t\t\twidth\t\t\n"
    "c:Kit.h@123@macro@K_LIMIT\t7\t0\tK_LIMIT\t\t\ti\t\t\t\t\t\t\t4294967295\t\t\t1\t\t\t\t\t\n"
    "c:@Ea@KMadeOdd@KMadeBad\t7\t0\tKMadeBad\t\t\tq\t\t\t\t\t\t\t-999\t\t\t1\t\t\t\t\t\n";

static bool put(const char *dir, const char *name, const char *text) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    if (!f) return false;
    fputs(text, f);
    return fclose(f) == 0;
}

static void drop(const char *dir, const char *name) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    unlink(path);
}

/* The declaration with this full name inside a type or extension with this name; n counts from 0. */
static const SdkBuildDecl *find(const SdkBuild *b, const char *parent, const char *full, int n) {
    static const SdkBuildDecl none;
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const SdkBuildDecl *d = &b->decls[i];
        if (strcmp(d->full_name, full) || strcmp(b->decls[d->parent].name ? b->decls[d->parent].name : "", parent)) continue;
        if (n-- == 0) return d;
    }
    return &none;
}

static const SdkBuildDecl *find_usr(const SdkBuild *b, const char *usr) {
    for (uint32_t i = 1; i < b->decl_count; i++)
        if (b->decls[i].usr && !strcmp(b->decls[i].usr, usr)) return &b->decls[i];
    return &b->decls[0];
}

static bool usr_is(const SdkBuildDecl *d, const char *usr) { return d->usr && !strcmp(d->usr, usr); }

static void check_members(const SdkBuild *b) {
    CHECK(usr_is(find(b, "KView", "init(name:)", 0), "c:objc(cs)KView(im)initWithName:"));
    const SdkBuildDecl *factory = find(b, "KView", "init(name:)", 1);
    CHECK(usr_is(factory, "c:objc(cs)KView(cm)viewWithNumber:"));
    CHECK(factory->foreign && (factory->foreign->flags & SDK_FOREIGN_FACTORY));
    const SdkBuildDecl *init = find(b, "KView", "init(frame:)", 0);
    CHECK(init->foreign && (init->foreign->flags & SDK_FOREIGN_DESIGNATED));
    CHECK(usr_is(find(b, "KView", "convert(_:from:)", 0), "c:objc(cs)KView(im)convertPoint:fromView:"));
    CHECK(usr_is(find(b, "KView", "convert(_:from:)", 1), "c:objc(cs)KView(im)convertRect:fromView:"));
    const SdkBuildDecl *async = find(b, "KView", "load()", 0), *handler = find(b, "KView", "load(completionHandler:)", 0);
    CHECK(async->foreign && (async->foreign->flags & SDK_FOREIGN_ASYNC_OF_HANDLER));
    CHECK(async->foreign && !strcmp(async->foreign->selector, "loadWithCompletionHandler:"));
    CHECK(handler->foreign && !(handler->foreign->flags & SDK_FOREIGN_ASYNC_OF_HANDLER));
    const SdkBuildDecl *save = find(b, "KView", "save(to:)", 0);
    CHECK(save->foreign && (save->foreign->flags & SDK_FOREIGN_ERROR_PARAM) && save->foreign->error_param == 1);
    const SdkBuildDecl *req = find(b, "KDelegate", "viewDidLoad(_:)", 0);
    CHECK((req->flags & SDK_DECL_PROTOCOL_MEMBER) && req->foreign && (req->foreign->flags & SDK_FOREIGN_OPTIONAL_REQ));
}

static void check_availability(const SdkBuild *b) {
    const SdkBuildDecl *tag = find(b, "KView", "tag", 0), *shared = find(b, "KView", "shared", 0);
    CHECK(tag->introduced == 3u << 16 && tag->deprecated == 9u << 16 && (tag->flags & SDK_DECL_DEPRECATED));
    CHECK(shared->deprecated == 0 && !(shared->flags & SDK_DECL_DEPRECATED));
    CHECK((tag->flags & SDK_DECL_MAIN_ACTOR) && !(shared->flags & SDK_DECL_MAIN_ACTOR));
    CHECK(shared->flags & SDK_DECL_STATIC);
    CHECK(find(b, "KView", "init(frame:)", 0)->introduced == 2u << 16);
    CHECK(find(b, "Mode", "fill", 0)->introduced == 9u << 16);
    CHECK(!(find(b, "", "Mode", 0)->flags & SDK_DECL_MAIN_ACTOR));
}

static void check_values(const SdkBuild *b) {
    const SdkBuildDecl *none = find(b, "Mode", "none", 0), *top = find(b, "Mode", "top", 0);
    CHECK(none->foreign && none->foreign->value_kind == 1 && none->foreign->int_value == -1);
    CHECK(top->foreign && top->foreign->kind == SDK_FOREIGN_ENUM_CASE && top->foreign->int_value == -1);
    const SdkBuildDecl *raw = find(b, "Mode", "rawValue", 0), *init = find(b, "Mode", "init(rawValue:)", 0);
    CHECK(raw->ast && usr_is(raw, "s:So9KViewModeV8rawValueSivp") && !strcmp(raw->mangled, "$sSo9KViewModeV8rawValueSivp"));
    CHECK(init->ast && init->ast->as.func_decl.failable.len == 1 && init->ast->as.func_decl.param_count == 1);
    CHECK(find(b, "Mode", "RawValue", 0)->kind == DECL_TYPEALIAS);
    CHECK(find(b, "Options", "Element", 0)->kind == DECL_TYPEALIAS && find(b, "Options", "rawValue", 0)->ast);
    CHECK(find(b, "Key", "rawValue", 0)->ast && find(b, "KError", "_nsError", 0)->ast);
    CHECK(find(b, "", "KSize", 0)->foreign && find(b, "", "KSize", 0)->foreign->size == 4);
    const SdkForeign *y = find(b, "KMatrix", "y", 0)->foreign;    /* of an unnamed struct at 4 */
    CHECK(y && y->offset == 8 && y->size == 4 && !strcmp(y->c_name, "y"));
    CHECK(find(b, "", "K_LIMIT", 0)->foreign && find(b, "", "K_LIMIT", 0)->foreign->int_value == 4294967295ll);
    const SdkForeign *bad = find(b, "", "KMadeBad", 0)->foreign;  /* of an error enum without a name */
    CHECK(bad && bad->kind == SDK_FOREIGN_CONSTANT && bad->value_kind == 1 && bad->int_value == -999);
}

static void check_kinds(const SdkBuild *b) {
    static const struct { const char *name; SdkForeignKind kind; const char *mangled; } types[] = {
        { "KView", SDK_FOREIGN_OBJC_CLASS, "$sSo5KViewC" }, { "KDelegate", SDK_FOREIGN_OBJC_PROTOCOL, "$sSo9KDelegateP" },
        { "Mode", SDK_FOREIGN_ENUM, "$sSo9KViewModeV" }, { "Options", SDK_FOREIGN_OPTION_SET, "$sSo12KViewOptionsV" },
        { "Key", SDK_FOREIGN_NEWTYPE, "$sSo4KKeya" }, { "KError", SDK_FOREIGN_ERROR_ENUM, "$sSC10KErrorCodeLeV" },
        { "KSize", SDK_FOREIGN_STRUCT, "$sSo5KSizeV" },
    };
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
        const SdkBuildDecl *d = find(b, "", types[i].name, 0);
        CHECK(d->foreign && d->foreign->kind == types[i].kind);
        CHECK(d->mangled && !strcmp(d->mangled, types[i].mangled));
    }
    CHECK(!find(b, "", "overlayOnly()", 0)->ast && !find(b, "", "alsoOverlay()", 0)->ast);
    CHECK(!find(b, "", "KMystery()", 0)->ast);               /* nothing says what it is */
    const SdkBuildDecl *vector = find(b, "", "KVector", 0);
    CHECK(usr_is(vector, "c:Kit.h@T@KVector") && vector->foreign && vector->foreign->size == 16);
    CHECK(!find(b, "", "KSize", 1)->ast && !find(b, "", "KMake(_:)", 1)->ast);   /* repeated; of the Swift part */
    const char *make = find(b, "", "KMake(_:)", 0)->usr;
    CHECK(make && !strcmp(make, "c:@F@KMake"));
    uint32_t extensions = 0;
    for (uint32_t i = 1; i < b->decl_count; i++) extensions += b->decls[i].kind == DECL_EXTENSION;
    CHECK(extensions == 6);
    /* The init that takes the fields stands in the struct, the function that a header names so in an extension. */
    CHECK(usr_is(find(b, "KPair", "init(a:)", 0), "s:So5KPairV1aABs5Int32V_tcfc"));
    const SdkBuildDecl *made = find_usr(b, "c:@F@KPairMake");
    CHECK(!strcmp(made->full_name ? made->full_name : "", "init(a:)") && b->decls[made->parent].kind == DECL_EXTENSION);
}

/* Declarations that only the table has. */
static void check_written(const SdkBuild *b) {
    const SdkBuildDecl *hidden = find(b, "", "__KHidden", 0), *kind = find(b, "__KHidden", "Kind", 0);
    if (!CHECK(hidden->ast && kind->ast)) return;
    CHECK(hidden->introduced == 12u << 16 && (hidden->flags & SDK_DECL_MAIN_ACTOR) && (hidden->mods & MOD_OPEN));
    CHECK(hidden->ast->as.type_decl.inherit_count == 2 && !strcmp(hidden->mangled, "$sSo7KHiddenC"));
    CHECK(hidden->conformances && !strcmp(hidden->conformances, "explicit:c:objc(pl)NSCoding"));
    CHECK(kind->foreign && kind->foreign->kind == SDK_FOREIGN_ENUM && find(b, "Kind", "one", 0)->ast);
    CHECK(usr_is(find(b, "Kind", "rawValue", 0), "s:So11KHiddenKindV8rawValueSivp"));
    CHECK(find(b, "Kind", "init(rawValue:)", 0)->ast && !find(b, "Kind", "init(rawValue:)", 1)->ast);
    const SdkBuildDecl *make = find(b, "__KHidden", "make()", 0), *update = find(b, "KView", "__update(_:)", 0);
    CHECK((make->flags & SDK_DECL_STATIC) && (make->flags & SDK_DECL_MAIN_ACTOR));
    CHECK(update->ast && (update->flags & SDK_DECL_MAIN_ACTOR) && !(update->flags & SDK_DECL_EXTENSION_MEMBER));
    CHECK(find(b, "KSize", "__scaled(by:)", 0)->introduced == (12u << 16 | 1u << 8));
    const SdkBuildDecl *hide = find(b, "KDelegate", "__viewDidHide(_:)", 0), *trim = find(b, "", "__trim(_:)", 0);
    CHECK((hide->flags & SDK_DECL_PROTOCOL_MEMBER) && hide->foreign && (hide->foreign->flags & SDK_FOREIGN_OPTIONAL_REQ));
    CHECK(trim->ast && b->decls[trim->parent].kind == DECL_EXTENSION);
    StrView text = b->modules[update->module].clang_text;
    CHECK(update->src_end <= text.len && !memcmp(text.ptr + update->src_end - 10, "__KHidden)", 10));
}

static void check_mode_names(const SdkBuild *b) {
    const SdkBuildDecl *tag = find(b, "KView", "tag", 0);
    uint32_t n = 0;
    for (uint32_t i = 1; i < b->decl_count; i++) n += (b->decls[i].flags & SDK_DECL_MODE_NAME) != 0;
    const SdkBuildDecl *save = find(b, "KView", "save(to:)", 0), *load = find(b, "KView", "load()", 0);
    CHECK(n == 3 && tag && !strcmp(tag->name, "tag") && !strcmp(tag->name_6, "__tag") && !strcmp(tag->full_name_6, "__tag"));
    CHECK(save && !strcmp(save->name, "save") && !strcmp(save->name_6, "__save") && !strcmp(save->full_name_6, "__save(to:)"));
    CHECK(load && (load->flags & SDK_DECL_MODE_NAME) && !load->name_6 && !load->full_name_6);
}

static void check_generics(const SdkBuild *b) {
    const SdkBuildDecl *box = find(b, "", "KBox", 0), *item = find(b, "KBox", "item(for:)", 0);
    if (!CHECK(box->generics && box->generics->param_count == 2 && box->generics->requirement_count == 2)) return;
    const SdkBuildGenerics *g = box->generics;
    CHECK(!strcmp(g->params[1].name, "Item") && g->params[1].depth == 0 && g->params[1].index == 1);
    CHECK(g->requirements[0].kind == SDK_REQ_CLASS_BOUND && !g->requirements[0].other);
    CHECK(g->requirements[1].kind == SDK_REQ_SUPERCLASS && g->requirements[1].other);
    CHECK(item->generics && item->generics->param_count == 2 && !(item->flags & SDK_DECL_GENERIC));
    const SdkBuildDecl *count = find(b, "", "count", 0), *state = find(b, "", "State", 0);
    CHECK(count->generics && count->generics->param_count == 2);
    CHECK(state->ast && !state->generics && !(state->flags & SDK_DECL_GENERICS_UNKNOWN));
    CHECK(find(b, "", "weight", 0)->flags & SDK_DECL_GENERICS_UNKNOWN);
    CHECK(!find(b, "", "KView", 0)->generics);
}

/* `Part` has the class of `Kit` again, with a member and an extension member that `Kit` has and one of its own. */
static void test_shared(void) {
    static const char text[] =
        "import Foundation\n@Swift.MainActor open class KView : Foundation.NSObject {\n"
        "    open var tag: Swift.Int\n}\n"
        "extension Part.KView {\n    open func save(to url: Foundation.URL) throws\n    open func own()\n}\n"
        "open class KOther : Foundation.NSObject {\n}\n";
    static const char table[] = "#path\tkind\tstatic\tusr\tdeclaration\tmangled\torigin\tconformances\tgenerics\tmodule\t"
        "available\tinherits\tmode6\n"
        "KView\tclass\t0\tc:objc(cs)KView\t@MainActor class KView\t$sSo5KViewC\tclang\t\t\tPart\t\t\t\n"
        "KView.tag\tvar\t0\tc:objc(cs)KView(py)tag\tvar tag: Int\t\tclang\t\t\tPart\t\t\t\n"
        "KView.save(to:)\tfunc\t0\tc:objc(cs)KView(im)saveToURL:error:\tfunc save(to url: URL) throws\t\tclang\t\t\tPart\t\t\t\n"
        "KView.own()\tfunc\t0\tc:objc(cs)KView(im)own\tfunc own()\t\tclang\t\t\tPart\t\t\t\n"
        "KOther\tclass\t0\tc:objc(cs)KOther\tclass KOther\t$sSo6KOtherC\tclang\t\t\tPart\t\t\t\n";
    char dir[] = "/tmp/test_sdk_clang.XXXXXX";
    if (!CHECK(mkdtemp(dir) != NULL)) return;
    CHECK(put(dir, "Kit.clang.swift", interface_text) && put(dir, "Kit.clang.tsv", table_text) &&
          put(dir, "Kit.facts.tsv", facts_text) && put(dir, "Part.clang.swift", text) && put(dir, "Part.clang.tsv", table));
    SdkBuild b;
    sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", NULL);
    b.allow_missing = true;
    SdkModuleId kit = sdk_build_add_module(&b, "Kit"), part = sdk_build_add_module(&b, "Part");
    CHECK(sdk_load_clang(&b, kit));
    const uint32_t before = b.decl_count;
    if (!CHECK(sdk_load_clang(&b, part))) printf("  %s\n", b.error);
    CHECK(b.decl_count == before + 4 && b.modules[part].decl_count == 3);   /* the alias, an extension with own(), KOther */
    const SdkBuildDecl *alias = &b.decls[before], *own = find(&b, "", "own()", 0);
    if (CHECK(b.decl_count > before && alias->kind == DECL_TYPEALIAS && !strcmp(alias->name, "KView") && !alias->usr)) {
        const AstType *t = alias->ast->as.alias_decl.aliased_type;
        CHECK(sv_eq_cstr(t->as.named.name.name, "KView") && sv_eq_cstr(t->as.named.base->as.named.name.name, "Kit"));
    }
    CHECK(own->module == part && (own->flags & SDK_DECL_MAIN_ACTOR) && b.decls[own->parent].kind == DECL_EXTENSION);
    CHECK(find(&b, "", "KOther", 0)->kind == DECL_CLASS && !find(&b, "KView", "tag", 1)->ast);
    sdk_build_free(&b);
    static const char *const files[] = { "Kit.clang.swift", "Kit.clang.tsv", "Kit.facts.tsv", "Part.clang.swift", "Part.clang.tsv" };
    for (int i = 0; i < 5; i++) drop(dir, files[i]);
    rmdir(dir);
}

static void test_small(void) {
    char dir[] = "/tmp/test_sdk_clang.XXXXXX";
    if (!CHECK(mkdtemp(dir) != NULL)) return;
    CHECK(put(dir, "Kit.clang.swift", interface_text) && put(dir, "Kit.clang.tsv", table_text) &&
          put(dir, "Kit.facts.tsv", facts_text));
    FILE *report = tmpfile();
    SdkBuild b;
    sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", report);
    static const char *const names[] = { "Swift", "Foundation", "CoreFoundation" };
    for (int i = 0; i < 3; i++) sdk_build_add_module(&b, names[i]);
    SdkModuleId kit = sdk_build_add_module(&b, "Kit");
    b.modules[kit].info.flags = SDK_MOD_CLANG;
    bool ok = sdk_load_clang(&b, kit);
    if (!CHECK(ok)) printf("  %s\n", b.error);
    if (ok) {
        check_members(&b);
        check_availability(&b);
        check_values(&b);
        check_kinds(&b);
        check_generics(&b);
        check_mode_names(&b);
        check_written(&b);
    }
    sdk_build_free(&b);
    if (report) fclose(report);
    CHECK(put(dir, "Kit.clang.swift", "public func (\n"));
    sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", NULL);
    CHECK(!sdk_load_clang(&b, sdk_build_add_module(&b, "Kit")) && b.error[0]);
    sdk_build_free(&b);
    drop(dir, "Kit.clang.swift");
    report = tmpfile();
    sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", report);
    CHECK(sdk_load_clang(&b, sdk_build_add_module(&b, "Kit")) && b.decl_count == 1 && report && ftell(report) > 0);
    sdk_build_free(&b);
    if (report) fclose(report);
    drop(dir, "Kit.clang.tsv");
    drop(dir, "Kit.facts.tsv");
    rmdir(dir);
}

/* ---- Extracted data ---- */

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static char **list_modules(const char *dir, size_t *count) {
    static const char suffix[] = ".clang.swift";
    char **names = NULL;
    size_t n = 0, cap = 0;
    DIR *d = opendir(dir);
    if (!d) return NULL;
    for (struct dirent *e; (e = readdir(d));) {
        size_t len = strlen(e->d_name), s = sizeof(suffix) - 1;
        if (e->d_name[0] == '.' || len <= s || strcmp(e->d_name + len - s, suffix)) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 64;
            char **more = realloc(names, cap * sizeof(*names));
            if (!more) exit(2);
            names = more;
        }
        names[n++] = strndup(e->d_name, len - s);
    }
    closedir(d);
    if (n) qsort(names, n, sizeof(*names), by_text);
    *count = n;
    return names;
}

/* Module names are also those that are only imported: types are written with them. */
static void add_imported(SdkBuild *b, const char *path) {
    SdkTsv t;
    if (!sdk_tsv_open(&t, path)) return;
    StrView f[4];
    for (int n; (n = sdk_tsv_row(&t, &b->arena, f, 4)) != 0;) {
        if (n < 0 || !sv_starts_with_cstr(f[0], "import ")) continue;
        StrView name = sv_make(f[0].ptr + 7, f[0].len - 7);
        const char *dot = memchr(name.ptr, '.', name.len);
        if (dot) name.len = (uint32_t)(dot - name.ptr);
        if (!sdk_build_find_module(b, name)) sdk_build_add_module(b, arena_copy_bytes(&b->arena, name.ptr, name.len));
    }
    sdk_tsv_close(&t);
}

static void check_generics_of(const SdkBuild *b) {
    uint32_t types = 0, members = 0, unknown = 0;
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const SdkBuildDecl *d = &b->decls[i];
        if (d->flags & SDK_DECL_GENERICS_UNKNOWN) {
            unknown++;
            const AstType *e = d->kind == DECL_EXTENSION ? d->ast->as.type_decl.ext_type : NULL;
            printf("generics unknown\t%s\t%s\t%.*s\t%s\n", b->modules[d->module].info.name, d->full_name,
                   e && e->kind == TYPE_NAMED ? (int)e->as.named.name.name.len : 0,
                   e && e->kind == TYPE_NAMED ? e->as.named.name.name.ptr : "", d->usr ? d->usr : "");
        }
        if (!d->generics) continue;
        if (!(d->flags & SDK_DECL_GENERIC)) { members++; continue; }
        types++;
        printf("generic\t%s\t%s:", b->modules[d->module].info.name, d->full_name);
        for (uint32_t k = 0; k < d->generics->param_count; k++) printf(" %s", d->generics->params[k].name);
        for (uint32_t k = 0; k < d->generics->requirement_count; k++) printf(" kind %d", (int)d->generics->requirements[k].kind);
        printf("\n");
    }
    printf("generic: %u with parameters of their own, %u by what contains them, %u not known\n", types, members, unknown);
}

static void check_trees(const SdkBuild *b, uint32_t first) {
    uint32_t no_tree = 0, no_kind = 0, no_parent = 0, no_mangled = 0;
    for (uint32_t i = first; i < b->decl_count; i++) {
        const SdkBuildDecl *d = &b->decls[i];
        no_tree += !d->ast || d->ast->kind != d->kind;
        no_kind += d->kind != DECL_EXTENSION && !d->foreign;
        no_parent += d->parent >= i;
        bool type = d->kind == DECL_CLASS || d->kind == DECL_STRUCT || d->kind == DECL_ENUM || d->kind == DECL_PROTOCOL;
        if (type && !d->mangled) {
            no_mangled++;
            printf("no mangled name\t%s\t%s\n", b->modules[d->module].info.name, d->full_name);
        }
    }
    CHECK(no_tree == 0);
    CHECK(no_kind == 0);
    CHECK(no_parent == 0);
    printf("types without mangled name: %u\n", no_mangled);
}

static void test_work(const char *dir, char **wanted, int wanted_count) {
    size_t count = 0;
    char **names = list_modules(dir, &count);
    if (!CHECK(names && count)) return;
    char path[1024];
    snprintf(path, sizeof(path), "%s/clang.report.tsv", dir);
    FILE *report = fopen(path, "w");
    SdkBuild b;
    sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", report);
    for (size_t i = 0; i < count; i++) {
        SdkModuleId m = sdk_build_add_module(&b, names[i]);
        b.modules[m].info.flags = SDK_MOD_CLANG;
        snprintf(path, sizeof(path), "%s/%s.swiftinterface", dir, names[i]);
        if (access(path, R_OK) == 0) b.modules[m].info.flags |= SDK_MOD_SWIFT;
    }
    for (size_t i = 0; i < count; i++) {
        snprintf(path, sizeof(path), "%s/%s.clang.swift", dir, names[i]);
        add_imported(&b, path);
    }
    if (!sdk_build_find_module(&b, sv_from_cstr("Swift"))) sdk_build_add_module(&b, "Swift");
    double t = now_ms();
    for (size_t i = 0; i < count; i++) {
        bool use = wanted_count == 0;
        for (int k = 0; k < wanted_count; k++) use = use || !strcmp(wanted[k], names[i]);
        if (!use) continue;
        b.error[0] = 0;
        if (!CHECK(sdk_load_clang(&b, (SdkModuleId)i + 1))) printf("  %s: %s\n", names[i], b.error);
    }
    printf("%zu modules, %u declarations, %.0f ms\n", count, b.decl_count - 1, now_ms() - t);
    check_trees(&b, 1);
    check_generics_of(&b);
    sdk_build_free(&b);
    if (report) fclose(report);
    for (size_t i = 0; i < count; i++) free(names[i]);
    free(names);
}

/* ---- Extraction, with small programs in the place of the tools ---- */

static const char interface_tool[] =
    "#!/bin/sh\n"
    "while [ $# -gt 1 ]; do [ \"$1\" = -o ] && o=$2; shift; done\n"
    "cp \"${0%/*}/text\" \"$o\"\n";

static const char shown_text[] =
    "import Base\nimport Base.KFixed\n// Base.KFixed\n@available(iOS 17.0, *)\n"
    "public func kfixed(_ x: Base.KFixed!, _ y: Swift.Int, _ z: Base.KSeen) -> [Base.KFixed]\n";

/* A module without a prepared graph makes it fail. */
static const char graph_tool[] =
    "#!/bin/sh\n"
    "while [ $# -gt 1 ]; do case $1 in -module-name) m=$2;; -output-dir) d=$2;; esac; shift; done\n"
    "cp \"${0%/*}/$m.graph\" \"$d/$m.symbols.json\" 2>/dev/null\n";

/* Answers the questions with `answers`: name, '-' when it cannot be used, message. */
static const char compiler_tool[] =
    "#!/bin/sh\n"
    "for c; do :; done\n"
    "grep -q 'import 1' \"$c\" && exit 1\n"
    "case \"$*\" in *-dump-ast*)\n"
    "    awk -v c=\"$c\" 'NR == FNR { if (/^typealias/ && /`__KRefined`/) t = $2; next }\n"
    "        index($0, \"(\" t \".self\") { print c \":\" FNR \":9: error: does not conform to '\\''Sendable'\\''\" }' \\\n"
    "        \"$c\" \"$c\" >&2\n"
    "    exec cat \"${0%/*}/tree\";;\n"
    "esac\n"
    "awk -F '\\t' -v c=\"$c\" 'NR == FNR { bad[$1] = $2 == \"-\"; say[$1] = $3; next }\n"
    "    { split($0, p, \"`\"); n = p[2] }\n"
    "    /^func P/ && bad[n] { print c \":\" FNR \":3: error: cannot find type '\\''\" n \"'\\'' in scope\" }\n"
    "    /^func Q/ && n == \"kname\" { print c \":\" FNR \":3: error: value of optional type must be unwrapped\" }\n"
    "    /^let V/ && say[n] { print c \":\" FNR \":3: error: \" say[n] }' \"${0%/*}/answers\" \"$c\" >&2\n"
    "exit 1\n";

#define TO_NEVER "' to specified type 'Never'\n"
static const char answers_text[] =
    "kfree\t+\tcannot convert value of type '(UnsafeMutableRawPointer?, Int) -> Void" TO_NEVER
    "ksort\t+\tcannot convert value of type '((Int, Int) -> Int, [Int]) -> Void" TO_NEVER
    "kname\t+\tcannot convert value of type '() -> UnsafePointer<CChar>?" TO_NEVER
    "kraw\t+\tcannot convert value of type '(Int, UnsafePointer<(Int, Int)>?) -> UnsafePointer<CChar>?" TO_NEVER
    "kgone\t-\tcannot convert value of type '() -> Void" TO_NEVER
    "kprint\t+\tcannot convert value of type '() -> Void" TO_NEVER
    "KLIMIT\t+\tcannot convert value of type 'Int32" TO_NEVER
    "kSecond\t+\t'KNumber' is not convertible to 'Never'\n"
    "kcode_t\t+\tcannot convert value of type 'kcode_t' (aka 'UInt64" "') to specified type 'Never'\n"
    "KFixed\t-\tcannot convert value of type 'KFixed' (aka 'Int32" TO_NEVER
    "KOther\t-\tcannot find type 'KOther' in scope\n";

static const char unseen_facts[] =
    "#usr\tkind\tflags\tc_type\n"
    "c:@Ea@kFirst@kSecond\t14\t0\tint\n"
    "c:@F@kextra\t5\t0\t\n"
    "c:@F@kfree\t5\t0\t\n"
    "c:@F@kgone\t5\t0\t\n"
    "c:@F@kname\t5\t0\t\n"
    "c:@F@kprint\t5\t16\t\n"
    "c:@F@kraw\t5\t0\t\n"
    "c:@F@ksort\t5\t0\t\n"
    "c:@T@KFixed\t16\t0\tint\n"
    "c:@T@KOther\t16\t0\tstruct other\n"
    "c:@T@kcode_t\t16\t0\tunsigned long long\n"
    "c:kit.h@9@macro@KLIMIT\t7\t0\tint\n"
    "c:objc(cs)KView\t1\t0\t\n";

#define SYMBOL(kind, usr, name, text) "{\"kind\":{\"identifier\":\"" kind "\"},\"identifier\":{\"precise\":\"" usr \
    "\"},\"pathComponents\":[\"" name "\"],\"declarationFragments\":[{\"kind\":\"text\",\"spelling\":\"" text "\"}]}"
#define CONFORMS(source, target, name) "{\"kind\":\"conformsTo\",\"source\":\"" source "\",\"target\":\"" target \
    "\",\"targetFallback\":\"" name "\"}"
static const char graph_text[] = "{\"symbols\":["
    SYMBOL("swift.class", "c:objc(cs)KView", "KView", "class KView") ","
    SYMBOL("swift.struct", "c:@E@k_mode", "k_mode", "struct k_mode") ","
    SYMBOL("swift.class", "c:@M@Kit@objc(cs)KSwift", "KSwift", "class KSwift") ","
    SYMBOL("swift.class", "c:objc(cs)KSwift", "KSwift", "class KSwift") ","
    SYMBOL("swift.class", "c:@M@Kit@objc(cs)KRefined", "KRefined", "class KRefined") ","
    SYMBOL("swift.class", "c:objc(cs)KWrongOne", "KWrongOne", "class KWrongOne") ","
    SYMBOL("swift.class", "c:objc(cs)KRefined", "__KRefined", "class __KRefined") ","
    SYMBOL("swift.class", "c:objc(cs)KOwnTwelve", "__KOwnTwelve", "class __KOwnTwelve") ","
    SYMBOL("swift.class", "c:objc(cs)KSetKeySetKey", "KSetKeySetKey", "class KSetKeySetKey") "],\"relationships\":["
    "{\"kind\":\"conformsTo\",\"source\":\"c:@E@k_mode\",\"target\":\"s:SY\","
    "\"targetFallback\":\"Swift.RawRepresentable\"},"
    CONFORMS("c:objc(cs)KRefined", "s:SH", "Swift.Hashable") ","
    CONFORMS("c:objc(cs)KRefined", "s:s8SendableP", "Swift.Sendable") "]}";
static const char extra_text[] = "{\"symbols\":["
    SYMBOL("swift.class", "c:objc(cs)KView", "KView", "class KView") ","
    SYMBOL("swift.func", "c:@F@kextra", "kextra()", "func kextra()") ","
    "{\"kind\":{\"identifier\":\"swift.func\"},\"identifier\":{\"precise\":\"c:@F@kfixed\"},\"pathComponents\":[\"kfixed()\"],"
    "\"declarationFragments\":[{\"kind\":\"text\",\"spelling\":\"func kfixed() -> \"},"
    "{\"kind\":\"typeIdentifier\",\"spelling\":\"KFixed\"}]}],\"relationships\":[]}";

#define NAMED(name) "{\"name\":{\"base_name\":{\"name\":\"" name "\"}},"
#define USE(name, usr, type) "{\"base_name\":\"" name "\",\"decl_usr\":\"" usr "\",\"type_usr\":\"" type "\"}"
static const char tree_text[] = "{\"items\":["
    NAMED("T0") "\"type\":\"$sSo5KViewCD\"}," NAMED("T4") "\"type\":\"$sSo6k_modeVD\"},"
    NAMED("T11") "\"type\":\"$s4Base9KWrongOneOD\"},"          /* its name finds a type of another module */
    NAMED("T12") "\"type\":\"$sSo8KRefinedCD\"},"
    NAMED("T16") "\"type\":\"$s3Kit12__KOwnTwelveCD\"},"          /* @objc(KOwnTwelve) class __KOwnTwelve */
    NAMED("T17") "\"type\":\"$sSo010KSetKeySetB0CD\"},"
    NAMED("R4") "\"body\":[" USE("rawValue", "s:So6k_modeV8rawValues6UInt32Vvp", "$ss6UInt32VD") ","
    USE("init", "s:So6k_modeV8rawValueABs6UInt32V_tcfc", "$sXeD") "]}]}";

static const char map_text[] =
    "framework module Kit {\n  umbrella header \"Kit.h\"\n"
    "  explicit module Extra { header \"Extra.h\" }\n  explicit module Broken { header \"Broken.h\" }\n}\n";

static bool put_tool(const char *dir, const char *name, const char *text) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    return put(dir, name, text) && chmod(path, 0700) == 0;
}

static char *read_all(const char *dir, const char *name) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "r");
    char *text = calloc(1, 1u << 16);
    if (f && text) text[fread(text, 1, (1u << 16) - 1, f)] = 0;
    if (f) fclose(f);
    return text;
}

static void check_rows(const char *rows) {
    static const char *const expected[] = {
        "\nKView\tclass\t0\tc:objc(cs)KView\tclass KView\t$sSo5KViewC\tclang\ts:s16SendableMetatypeP s:s8SendableP\t",
        "\nk_mode\tstruct\t0\tc:@E@k_mode\tstruct k_mode\t$sSo6k_modeV\tclang\ts:SY\t",
        "\nKSwift\tclass\t0\tc:@M@Kit@objc(cs)KSwift\tclass KSwift\t\tswift\t",
        "\nKSwift\tclass\t0\tc:objc(cs)KSwift\tclass KSwift\t\tswift\t",       /* from the generated header */
        "\nKRefined\tclass\t0\tc:@M@Kit@objc(cs)KRefined\tclass KRefined\t\tswift\t",
        "\n__KRefined\tclass\t0\tc:objc(cs)KRefined\tclass __KRefined\t$sSo8KRefinedC\tclang\ts:SH\t",
        "\nKWrongOne\tclass\t0\tc:objc(cs)KWrongOne\tclass KWrongOne\t\tclang\t\t",
        "\n__KOwnTwelve\tclass\t0\tc:objc(cs)KOwnTwelve\tclass __KOwnTwelve\t$s3Kit12__KOwnTwelveC\tclang\t",
        "\nKSetKeySetKey\tclass\t0\tc:objc(cs)KSetKeySetKey\tclass KSetKeySetKey\t$sSo010KSetKeySetB0C\tclang\t",
        "\nk_mode.rawValue\tvar\t0\ts:So6k_modeV8rawValues6UInt32Vvp\tvar rawValue: UInt32\t\timport\t",
        "\nk_mode.init(rawValue:)\tinit\t0\ts:So6k_modeV8rawValueABs6UInt32V_tcfc\tinit(rawValue: UInt32)\t\timport\t",
        "\nkextra()\tfunc\t0\tc:@F@kextra\tfunc kextra()\t",
        "\nkfree(_:_:)\tfunc\t0\tc:@F@kfree\tfunc kfree(_: UnsafeMutableRawPointer?, _: Int) -> Void\t",
        "\nksort(_:_:)\tfunc\t0\tc:@F@ksort\tfunc ksort(_: (Int, Int) -> Int, _: [Int]) -> Void\t",
        "\nkname()\tfunc\t0\tc:@F@kname\tfunc kname() -> UnsafePointer<CChar>?\t",
        "\nkraw(_:_:)\tfunc\t0\tc:@F@kraw\tfunc kraw(_: Int, _: UnsafePointer<(Int, Int)>?) -> UnsafePointer<CChar>!\t",
        "\nKLIMIT\tvar\t0\tc:kit.h@9@macro@KLIMIT\tvar KLIMIT: Int32 { get }\t",
        "\nkSecond\tvar\t0\tc:@Ea@kFirst@kSecond\tvar kSecond: KNumber { get }\t",
        "\nkcode_t\ttypealias\t0\tc:@T@kcode_t\ttypealias kcode_t = UInt64\t",
        "\nkfixed()\tfunc\t0\tc:@F@kfixed\tfunc kfixed() -> Int32\t",
    };
    static const char *const absent[] = { "kgone", "kprint", "KOther", "KFixed" };
    size_t n = sizeof(expected) / sizeof(expected[0]), lines = 0;
    for (size_t i = 0; i < n; i++)
        if (!CHECK(strstr(rows, expected[i]) != NULL)) printf("  %s\n", expected[i] + 1);
    for (size_t i = 0; i < 4; i++) CHECK(!strstr(rows, absent[i]));
    for (const char *p = rows; *p; p++) lines += *p == '\n';
    if (!CHECK(lines == n + 1)) printf("%s", rows);
}

/* Both tools show nothing for a module of this name: they are asked about a copy with another name. */
static const char shims_map[] =
    "module Before { header \"Before.h\" }\nmodule SwiftShims {\n  header \"A.h\"\n  export *\n}\n"
    "module After { header \"After.h\" }\n";

static void test_shims(void) {
    static const char *const parts[] = { "/usr", "/lib", "/swift", "/shims" };
    static const char *const files[] = { "swift-synthesize-interface", "swift-symbolgraph-extract", "swift-frontend", "answers",
        "tree", "text", "SwiftShimsCopy.graph", "map", "SwiftShims.clang.swift", "SwiftShims.clang.tsv" };
    static const char interface[] =
        "#!/bin/sh\n"
        "while [ $# -gt 1 ]; do case $1 in -o) o=$2;; -I) i=$2;; esac; shift; done\n"
        "cp \"$i/module.modulemap\" \"${0%/*}/map\"\ncp \"${0%/*}/text\" \"$o\"\n";
    char dir[] = "/tmp/test_sdk_clang.XXXXXX", sub[1024], expected[1024], err[1024] = "";
    if (!CHECK(mkdtemp(dir) != NULL)) return;
    snprintf(sub, sizeof(sub), "%s", dir);
    for (int i = 0; i < 4; i++) {
        snprintf(sub + strlen(sub), sizeof(sub) - strlen(sub), "%s", parts[i]);
        CHECK(mkdir(sub, 0700) == 0);
    }
    CHECK(put(sub, "module.modulemap", shims_map) && put_tool(dir, files[0], interface) &&
          put_tool(dir, files[1], graph_tool) && put_tool(dir, files[2], compiler_tool) && put(dir, files[3], "") &&
          put(dir, files[4], "{\"items\":[]}") &&
          put(dir, files[5], "public func sfree(_ x: SwiftShimsCopy.SHeap)\n") &&
          put(dir, files[6], "{\"symbols\":[" SYMBOL("swift.struct", "c:@S@SHeap", "SHeap", "struct SHeap")
              "],\"relationships\":[]}"));
    SdkExtract x = { dir, "arm64-apple-ios27.3-simulator", dir, dir, dir };
    if (!CHECK(sdk_extract_clang(&x, "SwiftShims", err, sizeof(err)))) printf("  %s\n", err);
    char *map = read_all(dir, "map"), *text = read_all(dir, files[8]), *rows = read_all(dir, files[9]);
    snprintf(expected, sizeof(expected), "module SwiftShimsCopy [system] {\n  export *\n  header \"%s/A.h\"\n}\n", sub);
    CHECK(map && !strcmp(map, expected));
    CHECK(text && !strcmp(text, "public func sfree(_ x: SwiftShims.SHeap)\n"));
    CHECK(rows && strstr(rows, "\nSHeap\tstruct\t0\tc:@S@SHeap\tstruct SHeap\t\tclang\t\t\tSwiftShims\t"));
    free(map);
    free(text);
    free(rows);
    drop(sub, "module.modulemap");
    for (int i = 3; i >= 0; i--) {
        rmdir(sub);
        *strrchr(sub, '/') = 0;
    }
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) drop(dir, files[i]);
    CHECK(rmdir(dir) == 0);
}

/* The tools show Double for a typedef that the compiler takes for CGFloat once CoreGraphics is loaded: `x`, but not
 * `t`. A declaration with a new type that the interface does not have is an error. */
static const char float_tool[] =
    "#!/bin/sh\nfor c; do :; done\n"
    "case \"$*\" in *-dump-ast*)\n"
    "    n=$(sed -n 's/^func I\\([0-9]*\\)() { let _: (CGFloat, Double) -> KPoint = `KPoint`.init(x:t:) }$/\\1/p' \"$c\")\n"
    "    [ \"$n\" ] && exec sed \"s/NUMBER/$n/\" \"${0%/*}/tree\"\n"
    "    echo '{\"items\":[]}'; exit 0;;\nesac\n"
    "grep -q '^import CoreGraphics' \"${c%/*}/load.swift\" || exit 1\ncase \"$*\" in *load.swift*) ;; *) exit 1;; esac\n"
    "awk -v c=\"$c\" -v q=\"'\" '\n"
    "    function say(t) { print c \":\" FNR \":9: error: cannot convert value of type \" q t q \" to specified type\" }\n"
    "    /x\\.`x`/ { say(\"CGFloat\") }\n"
    "    /x\\.`t`/ || /`kLimit`/ { say(\"Double\") }\n"
    "    /init/ { say(\"(CGFloat, Double) -> KPoint\") }' \"$c\" >&2\n"
    "exit 1\n";

#define FLOAT_TEXT(type) \
    "public var kLimit: Swift.Double { get }\n/* struct KPoint {\n var x: Double */\n" \
    "public struct KPoint : Swift.Sendable {\n\n    public init(x: " type ", t: Swift.Double)\n\n" \
    "    public var x: " type "\n\n    public var t: Swift.Double\n}\n" \
    "public struct KOther {\n    public var x: Swift.Double\n}\n"

static const char float_graph[] =
    "{\"symbols\":[" SYMBOL("swift.struct", "s:14CoreFoundation7CGFloatV", "CGFloat", "struct CGFloat") ","
    SYMBOL("swift.struct", "c:@S@KPoint", "KPoint", "struct KPoint") ","
    SYMBOL("swift.init", "s:So6KPointV1x1tABSd_Sdtcfc", "KPoint\",\"init(x:t:)", "init(x: Double, t: Double)") ","
    SYMBOL("swift.property", "c:@S@KPoint@FI@x", "KPoint\",\"x", "var x: Double") ","
    SYMBOL("swift.property", "c:@S@KPoint@FI@t", "KPoint\",\"t", "var t: Double") ","
    SYMBOL("swift.var", "c:@kLimit", "kLimit", "var kLimit: Double { get }") "],\"relationships\":[]}";

static const char float_tree[] =
    "{\"items\":[{\"name\":{\"base_name\":{\"name\":\"INUMBER\"}},\"body\":{\"base_name\":\"init\","
    "\"decl_usr\":\"s:So6KPointV1x1tAB14CoreFoundation7CGFloatV_Sdtcfc\"}}]}";

static void test_floats(void) {
    static const char *const files[] = { "swift-synthesize-interface", "swift-symbolgraph-extract", "swift-frontend", "text",
        "CoreFoundation.graph", "tree", "CoreFoundation.clang.swift", "CoreFoundation.clang.tsv" };
    char dir[] = "/tmp/test_sdk_clang.XXXXXX", err[1024] = "";
    if (!CHECK(mkdtemp(dir) != NULL)) return;
    CHECK(put_tool(dir, files[0], interface_tool) && put_tool(dir, files[1], graph_tool) && put_tool(dir, files[2], float_tool) &&
          put(dir, files[3], FLOAT_TEXT("Swift.Double")) && put(dir, files[4], float_graph) && put(dir, files[5], float_tree));
    SdkExtract x = { dir, "arm64-apple-ios27.3-simulator", dir, dir, dir };
    if (!CHECK(sdk_extract_clang(&x, "CoreFoundation", err, sizeof(err)))) printf("  %s\n", err);
    char *swift = read_all(dir, files[6]), *rows = read_all(dir, files[7]);
    if (!CHECK(swift && !strcmp(swift, FLOAT_TEXT("CoreFoundation.CGFloat")))) printf("%s", swift);
    CHECK(rows && strstr(rows, "\nKPoint.x\tvar\t0\tc:@S@KPoint@FI@x\tvar x: CGFloat\t"));
    CHECK(rows && strstr(rows, "\nKPoint.t\tvar\t0\tc:@S@KPoint@FI@t\tvar t: Double\t"));
    CHECK(rows && strstr(rows, "\ts:So6KPointV1x1tAB14CoreFoundation7CGFloatV_Sdtcfc\tinit(x: CGFloat, t: Double)\t"));
    free(swift);
    free(rows);
    CHECK(put(dir, files[3], "public struct KPoint {\n    public var t: Swift.Double\n}\n"));
    CHECK(!sdk_extract_clang(&x, "CoreFoundation", err, sizeof(err)) && strstr(err, "2 declarations with CGFloat, 0 in"));
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) drop(dir, files[i]);
    CHECK(rmdir(dir) == 0);
}

/* Notes beside a header give some declarations other names in mode 6. The graph of mode 6 has no name with `__`. */
static const char mode_graph_tool[] =
    "#!/bin/sh\nn=5\n"
    "while [ $# -gt 1 ]; do case $1 in -module-name) m=$2;; -output-dir) d=$2;; -swift-version) n=$2;; esac; shift; done\n"
    "cp \"${0%/*}/$m.$n.graph\" \"$d/$m.symbols.json\"\n";

static const char mode_tool[] =
    "#!/bin/sh\nfor c; do :; done\ncase \"$*\" in *-dump-ast*) echo '{\"items\":[]}'; exit 0;; esac\n"
    "case \"$*\" in *'-swift-version 6'*) none='`KPath`|x.`end`|x.`port`|x.`open`|x.`gone`|init.to:|'"
    "'x.`__gone`|x.`__port`|`__status`';;\n"
    "    *) none='`__|init.__to:';; esac\n"
    "awk -v c=\"$c\" -v none=\"$none\" '$0 ~ none { print c \":\" FNR \":9: error: value has no member\" }\n"
    "    !($0 ~ none) && /func q/ { print c \":\" FNR \":9: error: it is something else\" }' \"$c\" >&2\nexit 1\n";

#define FLOW(name, usr, text) SYMBOL("swift.property", "c:objc(cs)KFlow(py)" usr, "KFlow\",\"" name, text)
static const char mode_graph_5[] = "{\"symbols\":["
    SYMBOL("swift.class", "c:objc(cs)KPath", "KPath", "class KPath") ","
    SYMBOL("swift.property", "c:objc(cs)KPath(py)status", "KPath\",\"status", "var status: Int") ","
    SYMBOL("swift.class", "c:objc(cs)KFlow", "KFlow", "class KFlow") ","
    FLOW("end", "end", "var end: KPath") "," FLOW("port", "port", "var port: Int") "," FLOW("same", "same", "var same: Int") ","
    SYMBOL("swift.method", "c:objc(cs)KFlow(im)open:", "KFlow\",\"open(with:)", "func open(with: KPath)") ","
    SYMBOL("swift.method", "c:objc(cs)KFlow(im)gone", "KFlow\",\"gone()", "func gone()") ","
    SYMBOL("swift.init", "c:objc(cs)KFlow(im)initTo:", "KFlow\",\"init(to:)", "init(to: KPath)") "],\"relationships\":[]}";
static const char mode_graph_6[] = "{\"symbols\":["
    SYMBOL("swift.class", "c:objc(cs)KFlow", "KFlow", "class KFlow") ","
    FLOW("portNumber", "port", "var portNumber: Int") "," FLOW("same", "same", "var same: Int") "],\"relationships\":[]}";

static void test_modes(void) {
    static const char *const files[] = { "swift-synthesize-interface", "swift-symbolgraph-extract", "swift-frontend", "text",
        "Kit.5.graph", "Kit.6.graph", "Kit.clang.swift", "Kit.clang.tsv" };
    static const char *const names[][2] = {
        { "KPath\tclass", "__KPath" }, { "KPath.status\tvar", "" }, { "KFlow\tclass", "" }, { "KFlow.end\tvar", "__end" },
        { "KFlow.port\tvar", "portNumber" }, { "KFlow.same\tvar", "" }, { "KFlow.open(with:)\tfunc", "__open(with:)" },
        { "KFlow.gone()\tfunc", "?" }, { "KFlow.init(to:)\tinit", "init(__to:)" },
    };
    char dir[] = "/tmp/test_sdk_clang.XXXXXX", err[1024] = "";
    if (!CHECK(mkdtemp(dir) != NULL)) return;
    CHECK(put_tool(dir, files[0], interface_tool) && put_tool(dir, files[1], mode_graph_tool) &&
          put_tool(dir, files[2], mode_tool) && put(dir, files[3], "") && put(dir, files[4], mode_graph_5) &&
          put(dir, files[5], mode_graph_6));
    SdkExtract x = { dir, "arm64-apple-ios27.3-simulator", dir, dir, dir };
    if (!CHECK(sdk_extract_clang(&x, "Kit", err, sizeof(err)))) printf("  %s\n", err);
    char *rows = read_all(dir, files[7]);
    for (size_t i = 0; rows && i < sizeof(names) / sizeof(names[0]); i++) {
        const char *row = strstr(rows, names[i][0]), *end = row ? strchr(row, '\n') : NULL, *last = end;
        while (last && last[-1] != '\t') last--;
        const size_t n = strlen(names[i][1]);
        if (!CHECK(row && row[-1] == '\n' && (size_t)(end - last) == n && !memcmp(last, names[i][1], n)))
            printf("  %s\n", names[i][0]);
    }
    free(rows);
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) drop(dir, files[i]);
    CHECK(rmdir(dir) == 0);
}

static void test_extract(void) {
    static const char *const parts[] = { "/System", "/Library", "/Frameworks", "/Kit.framework", "/Modules" };
    static const char *const files[] = { "swift-synthesize-interface", "swift-symbolgraph-extract", "swift-frontend",
        "answers", "Kit.graph", "Kit.Extra.graph", "tree", "text", "Kit.facts.tsv", "Kit.clang.swift", "Kit.clang.tsv" };
    char dir[] = "/tmp/test_sdk_clang.XXXXXX", sub[1024], err[1024] = "";
    if (!CHECK(mkdtemp(dir) != NULL)) return;
    snprintf(sub, sizeof(sub), "%s", dir);
    for (int i = 0; i < 5; i++) {
        snprintf(sub + strlen(sub), sizeof(sub) - strlen(sub), "%s", parts[i]);
        CHECK(mkdir(sub, 0700) == 0);
    }
    CHECK(put(sub, "module.modulemap", map_text) && put_tool(dir, files[0], interface_tool) &&
          put_tool(dir, files[1], graph_tool) && put_tool(dir, files[2], compiler_tool) && put(dir, files[3], answers_text) &&
          put(dir, files[4], graph_text) && put(dir, files[5], extra_text) && put(dir, files[6], tree_text) &&
          put(dir, files[7], shown_text) &&
          put(dir, files[8], unseen_facts));
    SdkExtract x = { dir, "arm64-apple-ios27.3-simulator", dir, dir, dir };
    bool ok = sdk_extract_clang(&x, "Kit", err, sizeof(err));
    if (!CHECK(ok)) printf("  %s\n", err);
    char *rows = read_all(dir, "Kit.clang.tsv");
    if (ok && rows) check_rows(rows);
    char *text = read_all(dir, "Kit.clang.swift");
    CHECK(text && !strcmp(text, "import Base\nimport Base.KFixed\n// Base.KFixed\n@available(iOS 17.0, *)\n"
          "public func kfixed(_ x: Int32!, _ y: Swift.Int, _ z: Base.KSeen) -> [Int32]\n"));
    free(text);
    ok = sdk_extract_clang(&x, "Kit", err, sizeof(err));
    char *again = read_all(dir, "Kit.clang.tsv");
    CHECK(ok && rows && again && !strcmp(rows, again));
    CHECK(!sdk_extract_clang(&x, "Other", err, sizeof(err)) && err[0]);
    drop(dir, "Other.clang.swift");
    free(rows);
    free(again);
    drop(sub, "module.modulemap");
    for (int i = 4; i >= 0; i--) {
        rmdir(sub);
        *strrchr(sub, '/') = 0;
    }
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) drop(dir, files[i]);
    CHECK(rmdir(dir) == 0);                              /* nothing else is left */
}

static bool has_implicit_self_capture(const AstParam *p) {
    for (uint32_t i = 0; i < p->attrs.count; i++)
        if (sv_eq_cstr(p->attrs.items[i].name, "@_implicitSelfCapture")) return true;
    return false;
}

static void test_noescape(void) {
    static const char text[] =
        "open class BatchView {\n"
        "    open func performBatchUpdates(_ updates: (() -> Swift.Void)?, completion: ((Swift.Bool) -> Swift.Void)? = nil)\n"
        "    open func performBatchUpdates(_ updates: (() -> Swift.Void)?) async -> Swift.Bool\n"
        "    open func runThrows(_ block: (() -> Swift.Void)?) throws\n"
        "    open func runNonOpt(_ block: () -> Swift.Void)\n"
        "}\n"
        "public func memberFn(_ block: (() -> Swift.Void)?)\n";
    static const char table[] =
        "#path\tkind\tstatic\tusr\tdeclaration\tmangled\torigin\tconformances\tgenerics\tmodule\tavailable\tinherits\tmode6\n"
        "BatchView\tclass\t0\tc:objc(cs)BatchView\tclass BatchView\t$sSo9BatchViewC\tclang\t\t\tNoEsc\t\t\t\n"
        "BatchView.performBatchUpdates(_:completion:)\tfunc\t0\tc:objc(cs)BatchView(im)performBatchUpdates:completion:\tfunc performBatchUpdates(_ updates: (() -> Void)?, completion: ((Bool) -> Void)? = nil)\t\tclang\t\t\tNoEsc\t\t\t\n"
        "BatchView.performBatchUpdates(_:)\tfunc\t0\tc:objc(cs)BatchView(im)performBatchUpdates:completion:\tfunc performBatchUpdates(_ updates: (() -> Void)?) async -> Bool\t\tclang\t\t\tNoEsc\t\t\t\n"
        "BatchView.runThrows(_:)\tfunc\t0\tc:objc(cs)BatchView(im)runWithError:block:\tfunc runThrows(_ block: (() -> Void)?) throws\t\tclang\t\t\tNoEsc\t\t\t\n"
        "BatchView.runNonOpt(_:)\tfunc\t0\tc:objc(cs)BatchView(im)runNonOpt:\tfunc runNonOpt(_ block: () -> Void)\t\tclang\t\t\tNoEsc\t\t\t\n"
        "memberFn(_:)\tfunc\t0\tc:@F@memberFn\tfunc memberFn(_ block: (() -> Void)?)\t\tclang\t\t\tNoEsc\t\t\t\n";
    static const char facts[] =
        "#usr\tkind\tflags\tc_name\tselector\tsetter\tencoding\tsetter_encoding\tc_type\tsize\talign\toffset\tbits\t"
        "int_value\tfloat_value\tstr_value\tvalue_kind\terror_param\thandler_param\tc_body\tc_params\tstruct_fields\tnoescape_params\n"
        "c:@F@memberFn\t5\t65536\tmemberFn\t\t\tv24@?0^v8\t\tvoid (int, void (^)(void))\t\t\t0\t\t\t\t\t\t\t\t\t\t\t1\n"
        "c:objc(cs)BatchView\t1\t0\tBatchView\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\n"
        "c:objc(cs)BatchView(im)performBatchUpdates:completion:\t3\t64\t\tperformBatchUpdates:completion:\t\tv32@0:8@?16@?24\t\tvoid\t\t\t\t\t\t\t\t\t\t1\t\t\t\t0\n"
        "c:objc(cs)BatchView(im)runNonOpt:\t3\t0\t\trunNonOpt:\t\tv24@0:8@?16\t\tvoid\t\t\t\t\t\t\t\t\t\t\t\t\t\t0\n"
        "c:objc(cs)BatchView(im)runWithError:block:\t3\t32\t\trunWithError:block:\t\tB32@0:8^@16@?24\t\tBOOL\t\t\t\t\t\t\t\t\t0\t\t\t\t\t1\n";
    char dir[] = "/tmp/test_sdk_clang.XXXXXX";
    if (!CHECK(mkdtemp(dir) != NULL)) return;
    CHECK(put(dir, "NoEsc.clang.swift", text) && put(dir, "NoEsc.clang.tsv", table) && put(dir, "NoEsc.facts.tsv", facts));
    SdkBuild b;
    sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", NULL);
    b.allow_missing = true;
    SdkModuleId mod = sdk_build_add_module(&b, "NoEsc");
    if (!CHECK(sdk_load_clang(&b, mod))) printf("  %s\n", b.error);
    const SdkBuildDecl *batch = find(&b, "BatchView", "performBatchUpdates(_:completion:)", 0);
    const SdkBuildDecl *batch_async = find(&b, "BatchView", "performBatchUpdates(_:)", 0);
    const SdkBuildDecl *throws_fn = find(&b, "BatchView", "runThrows(_:)", 0);
    const SdkBuildDecl *non_opt = find(&b, "BatchView", "runNonOpt(_:)", 0);
    const SdkBuildDecl *member_fn = find(&b, "", "memberFn(_:)", 0);
    if (CHECK(batch && batch->ast && batch->ast->as.func_decl.param_count == 2)) {
        CHECK(has_implicit_self_capture(&batch->ast->as.func_decl.params[0]));
        CHECK(!has_implicit_self_capture(&batch->ast->as.func_decl.params[1]));
    }
    if (CHECK(batch_async && batch_async->ast && batch_async->ast->as.func_decl.param_count == 1))
        CHECK(has_implicit_self_capture(&batch_async->ast->as.func_decl.params[0]));
    if (CHECK(throws_fn && throws_fn->ast && throws_fn->ast->as.func_decl.param_count == 1))
        CHECK(has_implicit_self_capture(&throws_fn->ast->as.func_decl.params[0]));
    if (CHECK(non_opt && non_opt->ast && non_opt->ast->as.func_decl.param_count == 1))
        CHECK(!has_implicit_self_capture(&non_opt->ast->as.func_decl.params[0]));
    if (CHECK(member_fn && member_fn->ast && member_fn->ast->as.func_decl.param_count == 1))
        CHECK(has_implicit_self_capture(&member_fn->ast->as.func_decl.params[0]));
    sdk_build_free(&b);
    drop(dir, "NoEsc.clang.swift");
    drop(dir, "NoEsc.clang.tsv");
    drop(dir, "NoEsc.facts.tsv");
    CHECK(rmdir(dir) == 0);
}

static void test_printed_platform(void) {
    static const char text[] = "@available(tvOS)\npublic var enabled: Swift.Bool { get }\n";
    static const char table[] =
        "#path\tkind\tstatic\tusr\tdeclaration\tmangled\torigin\tconformances\tgenerics\tmodule\tavailable\tinherits\tmode6\n"
        "enabled\tvar\t0\tc:@enabled\tvar enabled: Bool { get }\t\tclang\t\t\tFlags\ttvOS, deprecated: 18.0\t\t\n";
    char dir[] = "/tmp/test_sdk_clang.XXXXXX";
    if (!CHECK(mkdtemp(dir) != NULL)) return;
    CHECK(put(dir, "Flags.clang.swift", text) && put(dir, "Flags.clang.tsv", table));
    SdkBuild b;
    sdk_build_init(&b, dir, "arm64-vendor-tvos20.0-simulator", NULL);
    ParseResult parsed;
    parse_source_file(&b.arena, text, sizeof text - 1, &parsed);
    CHECK(!parsed.ok && strstr(parsed.first_error.msg, "expected ','"));
    b.allow_missing = true;
    SdkModuleId mod = sdk_build_add_module(&b, "Flags");
    if (CHECK(sdk_load_clang(&b, mod))) {
        const SdkBuildDecl *d = find(&b, "", "enabled", 0);
        CHECK(d && d->deprecated == (18u << 16) && (d->flags & SDK_DECL_DEPRECATED));
    } else printf("  %s\n", b.error);
    sdk_build_free(&b);
    drop(dir, "Flags.clang.swift");
    drop(dir, "Flags.clang.tsv");
    CHECK(rmdir(dir) == 0);
}

int main(int argc, char **argv) {
    if (argc >= 3 && !strcmp(argv[1], "--work")) test_work(argv[2], argv + 3, argc - 3);
    else {
        test_small();
        test_printed_platform();
        test_shared();
        test_noescape();
        test_extract();
        test_shims();
        test_floats();
        test_modes();
    }
    printf("test_sdk_clang: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
