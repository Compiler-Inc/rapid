/* A module that imports others through their images sees the same facts as those modules see themselves. */
#include "modules.h"

#include "gate.h"
#include "tq.h"

#include <stdlib.h>
#include <unistd.h>

/* The checker, as far as these cases need it. */
const Ty *tq_infer_binding(OneCx *cx, const AstDecl *decl, uint32_t sub, const Dcl *scope) {
    uint32_t binding = 0;
    const AstPattern *pattern;
    (void)scope;
    (void)dcl_name_at(decl, sub, &binding, &pattern);
    const AstExpr *e = decl->as.var_decl.bindings[binding].init;
    const char *name = !e ? NULL : e->kind == EXPR_INT ? "Int" : e->kind == EXPR_STRING ? "String" : NULL;
    const Dcl *type = name ? dcl_find_type(cx, "Swift", name) : NULL;
    if (e && e->kind == EXPR_CALL && e->as.call.callee->kind == EXPR_IDENT) {
        type = dcl_find_type(cx, "Lib", "Private");
    }
    return type ? ty_nominal(cx, type, NULL, 0) : ty_unknown(cx);
}

static char folder[] = "/tmp/p06.XXXXXX";

static const char *image_path(OneCx *cx, const char *name) {
    return one_printf(cx->module->arena, "%s/%s.module", folder, name);
}

static const TestFile lib[] = {
    {"/x/One.swift",
     "import _Concurrency\n"
     "infix operator <+>\n"
     "public struct Point<T: Hashable>: Equatable where T: Sendable {\n"
     "    public var x, y: T\n"
     "    private let secret = 7\n"
     "    let kind = Private()\n"
     "    weak var owner: Base?\n"
     "    public private(set) var name: String = \"n\" { didSet { print(1) } }\n"
     "    var sum: Int { get { return 1 } nonmutating set { print(newValue) } }\n"
     "    public init(x: T, y: T, count: Int = 3, file: String = #file, then: @escaping (inout T) throws -> Void) { fatalError() }\n"
     "    @inlinable public mutating func go<U>(_ f: (Int, U) -> T, rest: U...) async throws -> [U: T]? where U: Hashable { return nil }\n"
     "    subscript(i: Int, j k: Int = 1) -> T { get { x } set { } }\n"
     "    public static func == (a: Point, b: Point) -> Bool { return a.secret == b.secret }\n"
     "    enum Kind: Int { case a = 1, b; case c }\n"
     "    subscript(row row: Int) -> Int { 1 }\n    subscript(row: Bool) -> Int { 1 }\n"
     "    static var shared = 3, other = \"s\"\n"
     "}\n"
     "public struct Plain { var a: Int; private var b = 2; var c: Int? }\n"
     "private struct Private { fileprivate func f() {} }\n"
     "public indirect enum Tree<L> { case leaf(L), node(left: Tree, right: Tree = .none); case none }\n"
     "public typealias Pair<A> = (first: A, second: Later)\n"},
    {"/x/Two.swift",
     "public final class Derived: Base { public var extra: Double? ; override func work(_ n: Int) -> Int { n } }\n"
     "open class Base { var stored = 1; open func work(_ n: Int) -> Int { n }; class func make() {}; required init(n: Int) {} ;\n"
     "    convenience init() { self.init(n: 1) }; deinit { print(2) } }\n"
     "class Empty {}\n"
     "public protocol Shape: Hashable { associatedtype Side: Sequence = [Int]; var side: Side { get }; init?(s: Side)\n"
     "    @MainActor func draw(on: any CustomStringConvertible & Sendable) }\n"
     "extension Shape where Side.Element == Int { public func area() -> Int { 3 } }\n"
     "extension Array where Element: Shape { public var shapes: Int { 1 } }\n"
     "@MainActor public class Screen { var title = \"t\"; nonisolated func plain() {} ; func shown() {} }\n"
     "public actor Store { var items: [String] = []; public func add(_ s: String) {}; nonisolated let id = 5 }\n"
     "public struct Later {}\n"
     "public func onMain(_ f: @escaping @MainActor () -> Void, _ g: @MainActor (Int) async -> Int) {}\n"
     "@globalActor public actor Other { public static let shared = Other() }\n"
     "public let limit = 10, word: String = \"w\"\n"
     "@available(iOS 27, *) public func latest() {}\n"
     "public func <+> (a: Int, b: Int) -> Int { a }\n"},
};

static ModuleDefines defines(OneCx *used, const char *symbol) {
    uint32_t since = 0;
    return dcl_module_defines(used, symbol, &since);
}

static void check_symbols(OneCx *used, const OneOptions *options) {
    static const char *const others[] = {"$s3Lib5PlainVMa", "$s3Lib5PlainVN", "$s3Lib5PlainVMn", "$s3Lib4BaseC4workyS2iFTq",
                                         "$s3Lib5limitSivau", "$s3Lib4TreeOMa", "$s3Lib5ShapeMp"};
    for (uint32_t i = 0; i < sizeof others / sizeof *others; i++) {
        if (!CHECK(defines(used, others[i]) == MODULE_DEFINES_YES)) fprintf(stderr, "    %s\n", others[i]);
    }
    CHECK((defines(used, "$s3Lib4BaseC4workyS2iFTj") == MODULE_DEFINES_YES) == options->evolution);
    CHECK((defines(used, "$s3Lib5EmptyCMa") == MODULE_DEFINES_YES) == options->testable);
    CHECK(defines(used, "$s3Lib5PlainVMb") != MODULE_DEFINES_YES);
}

/* The checker reads the tree of the image, and gets there the types that nobody wrote. */
static void check_written(OneCx *used, const char *type, const char *name, const char *want) {
    DclList found;
    const Dcl *in = dcl_find_type(used, "Lib", type);
    if (!CHECK(in && dcl_lookup(used, in, sv_from_cstr(name), &found)) || !CHECK(found.count == 1)) return;
    const AstType *t = found.items[0]->ast->as.var_decl.bindings[found.items[0]->sub].type;
    if (CHECK(t && t->kind == TYPE_NAMED && t->as.named.base)) CHECK(sv_eq_cstr(t->as.named.name.name, want));
}

static void round_trip(const char *what, const OneOptions *options) {
    OneCx *made = test_open("Lib", options, lib, 2);
    const char *own = dump_module(made, "Lib");      /* before anybody asks for witnesses, which adds what nobody wrote */
    made->module->promised = gate_index(made);
    const char *why = "", *path = image_path(made, what);
    if (!CHECK(module_image_write(made, path, &why))) fprintf(stderr, "    %s\n", why);
    const char *const images[] = {path};
    const OneOptions with = {.language_mode = 6, .module_images = images, .module_image_count = 1};
    static const TestFile app[] = {{"/y/App.swift", "import Lib\nlet p: Plain\nlet q: Private\nlet s: Lib.Later\n"}};
    OneCx *used = test_open("App", &with, app, 1);
    show_refusals(made, "Lib");
    show_refusals(used, "App");
    same_dump(what, own, dump_module(used, "Lib"));
    const Dcl *point = dcl_find_type(used, "Lib", "Point");
    check_symbols(used, options);
    check_written(used, "Base", "stored", "Int");
    check_written(used, "Point", "kind", "Private");
    check_written(used, "Point", "shared", "Int");
    check_written(used, "Point", "other", "String");
    CHECK(point && !(point->flags & DCL_F_RESILIENT) == !options->evolution);
    if (getenv("P06_DUMP")) puts(dump_module(used, "Lib"));
    DclList top;
    CHECK(dcl_top_level(used, 0, &top) && top.count == 3);
    CHECK_STR(ty_str(used, dcl_type(used, top.items[0])), "Lib.Plain");
    CHECK(!ty_known(dcl_type(used, top.items[1])));      /* private there */
    CHECK_STR(ty_str(used, dcl_type(used, top.items[2])), "Lib.Later");
    one_test_cx_free(used);
    one_test_cx_free(made);
}

/* B imports A, the program imports B only; C is not imported at all, and its image may as well be damaged by a rename. */
static void chain(void) {
    static const TestFile a[] = {{"/x/A.swift", "public struct A { public var n: Int }\nopen class Root { public init(a: Int) {} }\n"}};
    static const TestFile b[] = {{"/x/B.swift", "@_exported import A\npublic class Leaf: Root { public var a: A? }\n"
                                                "public func make() -> A { fatalError() }\n"}};
    static const TestFile app[] = {{"/x/App.swift", "import B\nlet one: A\nlet leaf: Leaf\n"}};
    const char *why = "";
    OneCx *ca = test_open("A", NULL, a, 1);
    const char *path_a = image_path(ca, "A");
    CHECK((ca->module->promised = gate_index(ca)) && module_image_write(ca, path_a, &why));
    const OneOptions with_a = {.language_mode = 6, .module_images = &path_a, .module_image_count = 1};
    OneCx *cb = test_open("B", &with_a, b, 1);
    const char *path_b = image_path(cb, "B"), *path_c = image_path(cb, "C");
    CHECK((cb->module->promised = gate_index(cb)) && module_image_write(cb, path_b, &why));
    OneCx *cc = test_open("C", NULL, a, 1);
    CHECK((cc->module->promised = gate_index(cc)) && module_image_write(cc, path_c, &why));
    const char *const images[] = {path_c, path_b, path_a};
    const OneOptions with = {.language_mode = 6, .module_images = images, .module_image_count = 3};
    OneCx *used = test_open("App", &with, app, 1);
    show_refusals(used, "App");
    CHECK(!dcl_module(used, sv_from_cstr("C")));
    CHECK(defines(used, "$s1AAAVMa") == MODULE_DEFINES_YES && defines(used, "$s1CAAVMa") != MODULE_DEFINES_YES);
    DclList top, inits;
    CHECK(dcl_top_level(used, 0, &top) && top.count == 2);
    CHECK_STR(ty_str(used, dcl_type(used, top.items[0])), "A.A");
    const Dcl *leaf = dcl_find_type(used, "B", "Leaf");
    if (CHECK(leaf && dcl_lookup(used, leaf, sv_from_cstr("init"), &inits)) && CHECK(inits.count == 1)) {
        CHECK_STR(ty_str(used, dcl_type(used, inits.items[0])), "(Swift.Int) -> B.Leaf");
    }
    same_dump("B", dump_module(cb, "B"), dump_module(used, "B"));
    one_test_cx_free(used);
    one_test_cx_free(cc);
    one_test_cx_free(cb);
    one_test_cx_free(ca);
}

/* `package` declarations are seen in the same package only. */
static void packages(void) {
    static const TestFile lib_file[] = {{"/x/Lib.swift", "package struct Box { package var n: Int }\n"}};
    static const TestFile app[] = {{"/x/App.swift", "import Lib\nlet box: Box\n"}};
    static const struct { const char *ours, *name; bool seen; } cases[] = {{"one", "one", true}, {"one", "two", false}, {"one", NULL, false}, {NULL, "two", false}};
    const char *why = "";
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const OneOptions as_lib = {.language_mode = 6, .package_name = cases[i].ours};
        OneCx *made = test_open("Lib", &as_lib, lib_file, 1);
        const char *path = image_path(made, "package");
        CHECK(module_image_write(made, path, &why));
        const OneOptions with = {.language_mode = 6, .package_name = cases[i].name, .module_images = &path, .module_image_count = 1};
        OneCx *used = test_open("App", &with, app, 1);
        DclList top;
        if (CHECK(dcl_top_level(used, 0, &top) && top.count == 1)) CHECK(ty_known(dcl_type(used, top.items[0])) == cases[i].seen);
        one_test_cx_free(used);
        one_test_cx_free(made);
    }
}

/* Refused, each with a reason. */
static void wrong_images(void) {
    static const TestFile app[] = {{"/x/App.swift", "import Lib\n"}};
    OneCx *made = test_open("Lib", NULL, lib, 2);
    const char *why = "", *path = image_path(made, "Lib");
    CHECK(module_image_write(made, path, &why));
    const struct { const char *name, *images[2]; uint32_t count; const char *target; } cases[] = {
        {"App", {"/nowhere/x.module"}, 1, NULL}, {"App", {path, path}, 2, NULL}, {"Lib", {path}, 1, NULL},
        {"App", {path}, 1, "arm64-apple-macos15.0"}, {"App", {path}, 1, "arm64-apple-ios18.0"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        OneCx *cx = one_test_cx(cases[i].name);
        OneOptions *o = test_options(cx);
        o->module_images = cases[i].images;
        o->module_image_count = cases[i].count;
        if (cases[i].target) o->target = cases[i].target;
        cx->module->files[0].source = test_parse(cx, app[0].path, app[0].text);
        CHECK(dcl_add_prelude(cx, p06_prelude, sizeof p06_prelude - 1, &why));
        const uint32_t before = cx->refusals.count;
        CHECK(!dcl_add_module_images(cx));
        CHECK(cx->refusals.count > before && cx->refusals.items[before].why == ONE_WHY_UNKNOWN);
        one_test_cx_free(cx);
    }
    one_test_cx_free(made);
}

/* Only the body of an inlinable function tells an importer what is behind its `some`; it asks the runtime for others. */
static void opaque_results(void) {
    static const TestFile lib_file[] = {{"/x/Lib.swift",
        "public protocol P {}\nextension Int: P {}\npublic func closed() -> some P { 1 }\n"
        "@inlinable public func handed() -> some P { 1 }\n@inlinable public dynamic func replaced() -> some P { 1 }\n"
        "@available(iOS 27, *) @_alwaysEmitIntoClient public func pasted() -> some P { 1 }\n"}};
    static const TestFile app[] = {{"/x/App.swift", "import Lib\n"}};
    static const struct { const char *name; bool known; } cases[] = {{"closed", false}, {"handed", true}, {"replaced", false}, {"pasted", true}};
    const char *why = "";
    OneCx *made = test_open("Lib", NULL, lib_file, 1);
    const Ty *types[] = {ty_nominal(made, dcl_find_type(made, "Swift", "Int"), NULL, 0)};
    DclVec found = {0};
    const DclFile *own = dcl_rec(dcl_this_module(made))->mod->files.items[0];
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        found.count = 0;
        if (CHECK(dcl_lookup_top(made, own, sv_from_cstr(cases[i].name), false, &found) && found.count == 1)) {
            CHECK(dcl_set_opaque(made, found.items[0], types, 1));
        }
    }
    const char *path = image_path(made, "opaque");
    CHECK(module_image_write(made, path, &why));
    const OneOptions with = {.language_mode = 6, .module_images = &path, .module_image_count = 1};
    OneCx *used = test_open("App", &with, app, 1);
    own = dcl_rec(dcl_this_module(used))->mod->files.items[0];
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        found.count = 0;
        if (!CHECK(dcl_lookup_top(used, own, sv_from_cstr(cases[i].name), false, &found) && found.count == 1)) continue;
        const Ty *behind = dcl_opaque_underlying(used, found.items[0], 0);
        if (cases[i].known) CHECK_STR(behind ? ty_str(used, behind) : "nothing", "Swift.Int");
        else CHECK(!behind);
    }
    one_test_cx_free(used);
    one_test_cx_free(made);
}

/* The arguments are looked up in the file of the extension: not in the module that is being compiled. */
static void extended_arguments(void) {
    static const TestFile lib_file[] = {{"/x/Lib.swift", "struct Hidden {}\npublic struct Box<T> {}\nextension Box<Hidden> { public var a: Int { 1 } }\n"}};
    static const TestFile app[] = {{"/x/App.swift", "import Lib\nstruct Hidden {}\n"}};
    const char *why = "";
    OneCx *made = test_open("Lib", NULL, lib_file, 1);
    const char *path = image_path(made, "arguments");
    CHECK(module_image_write(made, path, &why));
    const OneOptions with = {.language_mode = 6, .module_images = &path, .module_image_count = 1};
    OneCx *used = test_open("App", &with, app, 1);
    const Dcl *ext = dcl_rec(dcl_module(used, sv_from_cstr("Lib")))->mod->files.items[0]->top.items[2];
    const GenSig *sig = NULL;
    CHECK(dcl_sig(used, ext, &sig) && sig && sig->req_count == 1);
    if (sig && sig->req_count) CHECK_STR(ty_str(used, sig->reqs[0].type), "Lib.Hidden");
    one_test_cx_free(used);
    one_test_cx_free(made);
}

/* What nobody has to write holds in every module, belongs to the type, and is not stated again by an extension elsewhere. */
static void unwritten_conformances(void) {
    static const TestFile lib_file[] = {{"/x/Lib.swift",
        "public enum Plain { case a, b }\npublic enum Raw: Int { case a = 1, b }\npublic enum Full { case a(Int), b }\n"
        "public enum Empty {}\npublic struct Box { public enum Kind { case a } }\npublic actor Store {}\n"
        "public enum Own { case a }\nextension Own: Equatable { public static func == (a: Own, b: Own) -> Bool { true } }\n"}};
    static const TestFile app[] = {{"/x/App.swift",
        "import Lib\nextension Plain: Comparable { public static func < (a: Plain, b: Plain) -> Bool { false } }\n"}};
    static const struct { const char *type; DclKnown proto; char where; } cases[] = {
        {"Plain", DCL_K_EQUATABLE, 't'}, {"Plain", DCL_K_HASHABLE, 't'}, {"Plain", DCL_K_RAW_REPRESENTABLE, 0},
        {"Raw", DCL_K_EQUATABLE, 't'}, {"Raw", DCL_K_RAW_REPRESENTABLE, 't'}, {"Full", DCL_K_EQUATABLE, 0},
        {"Empty", DCL_K_EQUATABLE, 0}, {"Kind", DCL_K_HASHABLE, 't'}, {"Store", DCL_K_ACTOR, 't'},
        {"Own", DCL_K_EQUATABLE, 'e'}, {"Own", DCL_K_HASHABLE, 't'},
    };
    const char *why = "";
    OneCx *made = test_open("Lib", NULL, lib_file, 1);
    const char *path = image_path(made, "unwritten");
    CHECK(module_image_write(made, path, &why));
    const OneOptions with = {.language_mode = 6, .module_images = &path, .module_image_count = 1};
    OneCx *used = test_open("App", &with, app, 1);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const Dcl *type = dcl_find_type(used, "Lib", cases[i].type), *proto = dcl_known(used, cases[i].proto);
        const DclConf *c = NULL;
        DclList kinds;
        if (!type && dcl_lookup(used, dcl_find_type(used, "Lib", "Box"), sv_from_cstr(cases[i].type), &kinds) && kinds.count) {
            type = kinds.items[0];
        }
        if (!CHECK(type && proto && dcl_find_conformance(used, type, proto, &c))) continue;
        const char where = !c ? 0 : c->where == type ? 't' : 'e';
        if (!CHECK(where == cases[i].where)) fprintf(stderr, "    %s, protocol %d\n", cases[i].type, (int)cases[i].proto);
        if (where) CHECK(c->derived == (where == 't') && !c->implied);
    }
    const DclConf *const *here;
    uint32_t count = 0;
    CHECK(dcl_conformances(used, dcl_find_type(used, "Lib", "Plain"), &here, &count) && count == 1);
    if (count) CHECK(dcl_is_known(used, here[0]->proto, DCL_K_COMPARABLE));
    one_test_cx_free(used);
    one_test_cx_free(made);
}

/* What a library that may evolve says to its clients, and what each file of a client may see. */
static void promises(void) {
    static const TestFile inner[] = {{"/x/Inner.swift", "public struct Hidden {}\n@_spi(X) public struct Deep {}\n"}};
    static const TestFile lib_files[] = {{"/x/Lib.swift",
        "public import Inner\n"
        "public struct Open { public struct In {}\n struct Own {} }\n"
        "package struct Pack {}\n"
        "@usableFromInline struct Used {}\n"
        "@frozen public struct Fixed {}\n"
        "@frozen package struct FixedPack {}\n"
        "struct Own {}\n"
        "@_spi(A) public struct Secret {}\n"
        "@_spi(A) public struct Both { @_spi(B) public struct Other {}\n public struct Same {} }\n"
        "@available(macOS 28.0, iOS 29.0, *) public struct Late { public struct In {} }\n"
        "@available(iOS 29.0, *) public struct Elsewhere {}\n"},
        {"/x/More.swift", "@_exported import Deeper\n"}};
    static const TestFile deeper[] = {{"/x/Deeper.swift", "@_spi(X) public struct Below {}\npublic struct Plain {}\n"}};
    static const TestFile app[] = {
        {"/y/A.swift", "@_weakLinked import Lib\nlet a: Secret\nlet b: Hidden\nlet c: Open.In\nlet d: Below\nlet e: Plain\n"},
        {"/y/B.swift", "@_spi(A) @_weakLinked import Lib\nlet f: Secret\nlet g: Both.Same\nlet h: Both.Other\n"},
        {"/y/C.swift", "@_spi(Q) @_spi(X) @_weakLinked import Lib\nlet i: Below\nlet j: Secret\n"}};
    static const char *const seen[] = {NULL, NULL, "Lib.Open.In", NULL, "Deeper.Plain",
                                       "Lib.Secret", "Lib.Both.Same", NULL, "Deeper.Below", NULL};
    static const struct { const char *name; bool resilient; uint32_t since; } types[] = {
        {"Open", true, 0}, {"Pack", true, 0}, {"Used", true, 0}, {"Fixed", false, 0}, {"FixedPack", false, 0}, {"Own", false, 0},
        {"Late", true, 28u << 16}, {"Elsewhere", true, 0}};
    const char *why = "";
    const OneOptions evolving = {.language_mode = 6, .evolution = true, .package_name = "one"};
    OneCx *ci = test_open("Inner", &evolving, inner, 1), *cd = test_open("Deeper", &evolving, deeper, 1);
    const char *const first[] = {image_path(ci, "Inner"), image_path(cd, "Deeper")};
    CHECK(module_image_write(ci, first[0], &why) && module_image_write(cd, first[1], &why));
    OneOptions with = evolving;
    with.module_images = first;
    with.module_image_count = 2;
    OneCx *cl = test_open("Lib", &with, lib_files, 2);
    const char *const all[] = {first[0], first[1], image_path(cl, "Lib")};
    CHECK(module_image_write(cl, all[2], &why));
    with = (OneOptions){.language_mode = 6, .package_name = "one", .module_images = all, .module_image_count = 3};
    OneCx *used = test_open("App", &with, app, 3);
    test_options(used)->platform = 1;
    test_options(used)->min_os = 26u << 16;
    for (size_t i = 0; i < sizeof types / sizeof types[0]; i++) {
        const Dcl *d = dcl_find_type(used, "Lib", types[i].name);
        if (!CHECK(d != NULL)) continue;
        if (!CHECK(!(d->flags & DCL_F_RESILIENT) == !types[i].resilient)) fprintf(stderr, "    %s\n", types[i].name);
        CHECK(dcl_introduced(used, d) == types[i].since);
        CHECK(dcl_is_weakly_imported(used, d));
    }
    const Dcl *plain = dcl_find_type(used, "Deeper", "Plain"), *hidden = dcl_find_type(used, "Inner", "Hidden");
    CHECK(plain && dcl_is_weakly_imported(used, plain));
    CHECK(hidden && !dcl_is_weakly_imported(used, hidden));
    size_t at = 0;
    for (uint32_t f = 0; f < 3; f++) {
        DclList top;
        if (!CHECK(dcl_top_level(used, f, &top))) continue;
        for (uint32_t i = 0; i < top.count && at < sizeof seen / sizeof seen[0]; i++, at++) {
            const Ty *t = dcl_type(used, top.items[i]);
            if (!CHECK(ty_known(t) == (seen[at] != NULL))) fprintf(stderr, "    %.*s\n", (int)top.items[i]->name.len, top.items[i]->name.ptr);
            else if (seen[at]) CHECK_STR(ty_str(used, t), seen[at]);
        }
    }
    CHECK(at == sizeof seen / sizeof seen[0]);
    one_test_cx_free(used);
    one_test_cx_free(cl);
    one_test_cx_free(cd);
    one_test_cx_free(ci);
}

/* What Objective-C sees without a mark is no word of the image, so the importer has to find it like the module itself. */
static void seen_by_objc(void) {
    static const TestFile lib_file[] = {{"/x/Lib.swift",
        "@objc public protocol Named { @objc(who) var name: Int { get } }\n"
        "public struct Plain {}\n"
        "@objcMembers public class Base { public var n: Int = 1\n public var own: Plain = Plain()\n @nonobjc public var not: Int = 1 }\n"
        "public class Sub: Base { public override var n: Int { get { 2 } set {} }\n public var more: Int { 3 } }\n"
        "public class Thing : Named { public var name: Int { 1 }\n public var other: Int { 1 } }\n"
        "extension Base { public var added: Int { 4 } }\n"
        "public class Late {}\nextension Late: Named { public var name: Int { 1 } }\n"}};
    static const TestFile app[] = {{"/x/App.swift", "import Lib\n"}};
    static const struct { const char *type, *member; uint32_t flags; } cases[] = {
        {"Late", "name", DCL_F_OBJC | DCL_F_DYNAMIC},
        {"Base", "n", DCL_F_OBJC}, {"Base", "own", 0}, {"Base", "not", 0}, {"Sub", "n", DCL_F_OBJC}, {"Sub", "more", DCL_F_OBJC},
        {"Thing", "name", DCL_F_OBJC}, {"Thing", "other", 0}, {"Base", "added", DCL_F_OBJC | DCL_F_DYNAMIC}};
    const char *why = "";
    OneCx *made = test_open("Lib", NULL, lib_file, 1);
    const char *path = image_path(made, "objc");
    CHECK(module_image_write(made, path, &why));
    const OneOptions with = {.language_mode = 6, .module_images = &path, .module_image_count = 1};
    OneCx *used = test_open("App", &with, app, 1);
    CHECK(dcl_infer_all(made) && dcl_infer_all(used));
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        OneCx *const both[] = {made, used};
        for (size_t k = 0; k < 2; k++) {
            DclList found;
            const Dcl *type = dcl_find_type(both[k], "Lib", cases[i].type);
            if (!CHECK(type && dcl_lookup(both[k], type, sv_from_cstr(cases[i].member), &found) && found.count)) continue;
            const Dcl *d = found.items[0];
            for (uint32_t n = 1; n < found.count; n++) if (found.items[n]->parent == type) d = found.items[n];
            if (!CHECK((d->flags & (DCL_F_OBJC | DCL_F_DYNAMIC)) == cases[i].flags))
                fprintf(stderr, "    %s.%s, %s\n", cases[i].type, cases[i].member, k ? "imported" : "in its module");
        }
    }
    static const char *const named[] = {"Thing", "Late"};                   /* stated by the type, and by its extension */
    for (size_t i = 0; i < 2; i++) {
        const Dcl *type = dcl_find_type(used, "Lib", named[i]);
        DclList protocols;
        bool found = false;
        if (!CHECK(type && dcl_protocols_in_build(used, type, &protocols))) continue;
        for (uint32_t k = 0; k < protocols.count; k++) found |= sv_eq(protocols.items[k]->name, sv_from_cstr("Named"));
        CHECK(found);
    }
    one_test_cx_free(used);
    one_test_cx_free(made);
}

/* An importer finds an implied conformance at the extension where its module has it: here never at the one
 * with a condition, nor at the one that is not available. */
static void implied_conformances(void) {
    static const TestFile lib_files[] = {{"/x/A.swift",
        "public protocol P0 {}\npublic protocol PA: P0 {}\npublic protocol PB: PA {}\npublic protocol PC: P0 {}\n"
        "public struct Through<T> {}\npublic struct Beside<T> {}\npublic struct Gone<T> {}\n"
        "extension Through: PB where T: P0 {}\nextension Beside: PC where T: P0 {}\n"
        "@available(*, unavailable) extension Gone: PC {}\n"},
        {"/x/B.swift", "extension Through: PA {}\nextension Beside: PA {}\nextension Gone: PA {}\n"}};
    static const TestFile app[] = {{"/x/App.swift", "import Lib\n"}};
    const char *why = "";
    OneCx *made = test_open("Lib", NULL, lib_files, 2);
    const char *path = image_path(made, "implied");
    CHECK(module_image_write(made, path, &why));
    const OneOptions with = {.language_mode = 6, .module_images = &path, .module_image_count = 1};
    OneCx *used = test_open("App", &with, app, 1);
    OneCx *const both[] = {made, used};
    for (size_t i = 0; i < sizeof both / sizeof both[0]; i++) {
        const Dcl *proto = dcl_find_type(both[i], "Lib", "P0");
        static const char *const types[] = {"Through", "Beside", "Gone"};
        for (size_t k = 0; k < sizeof types / sizeof types[0]; k++) {
            const DclConf *c = NULL;
            CHECK(dcl_find_conformance(both[i], dcl_find_type(both[i], "Lib", types[k]), proto, &c));
            if (CHECK(c != NULL)) CHECK(c->implied && !c->conditional && !c->unavailable);
        }
    }
    one_test_cx_free(used);
    one_test_cx_free(made);
}

/* Any Swift files, each as a module of its own: what an importer sees equals what the module sees. */
static void other_files(char *const *paths, int count) {
    uint32_t compared = 0, left = 0;
    for (int i = 0; i < count; i++) {
        FILE *f = fopen(paths[i], "rb");
        if (!CHECK(f != NULL)) continue;
        OneCx *made = one_test_cx("Lib");
        OneText text = {.arena = made->arena};
        char buffer[4096];
        for (size_t n; (n = fread(buffer, 1, sizeof buffer, f)) > 0;) one_text_sv(&text, sv_make(buffer, (uint32_t)n));
        fclose(f);
        ParseResult parsed;
        SourceFile *source = parse_source_file(made->module->arena, text.items ? text.items : "", text.count, &parsed);
        const char *why = "";
        made->module->opening = made;
        made->module->files = ONE_NEW_N(made->module->arena, OneFile, 1);
        made->module->file_count = 1;
        made->module->files[0] = (OneFile){.path = "/x/Lib.swift", .source = source};    /* nobody imports a main.swift */
        /* What needs more of the library than there is here, or an expansion, is not the matter of this test. */
        bool ok = parsed.ok && dcl_add_prelude(made, p06_prelude, sizeof p06_prelude - 1, &why) && dcl_add_names(made, source, 0);
        if (ok) (void)dcl_add_members(made, source, 0);
        const char *path = image_path(made, "file");
        if (ok && !module_image_write(made, path, &why)) { ok = CHECK(!"no image"); fprintf(stderr, "    %s: %s\n", paths[i], why); }
        if (ok) {
            const OneOptions with = {.language_mode = 6, .module_images = &path, .module_image_count = 1};
            static const TestFile app[] = {{"/y/App.swift", "import Lib\n"}};
            OneCx *used = test_open("App", &with, app, 1);
            if (!same_dump(paths[i], dump_module(made, "Lib"), dump_module(used, "Lib")) || used->refusals.count) {
                show_refusals(used, paths[i]);
            }
            one_test_cx_free(used);
            compared++;
        } else {
            left++;
        }
        one_test_cx_free(made);
    }
    printf("%u modules compared, %u not entered\n", compared, left);
}

/* NonisolatedNonsendingByDefault turns async funcs (including ones written `nonisolated`) into DCL_ISO_CALLER,
 * and an importer with or without the feature must see that same isolation from the module image. */
static void nonisolated_nonsending_default(void) {
    static const TestFile files[] = {{"/x/Async.swift",
        "import _Concurrency\n"
        "public nonisolated func stay() async {}\n"
        "public func plainAsync() async {}\n"
        "public struct Box {\n"
        "    public nonisolated func method() async {}\n"
        "}\n"}};
    static const TestFile app[] = {{"/y/App.swift", "import Lib\n"}};
    static const char *const features[] = {"NonisolatedNonsendingByDefault"};
    const OneOptions opts = {.language_mode = 6, .features = features, .feature_count = 1};
    const char *why = "";
    OneCx *made = test_open("Lib", &opts, files, 1);
    const char *path = image_path(made, "nonsending");
    if (!CHECK(module_image_write(made, path, &why))) fprintf(stderr, "    %s\n", why);
    const OneOptions with = {.language_mode = 6, .module_images = &path, .module_image_count = 1};
    OneCx *used = test_open("App", &with, app, 1);
    const Dcl *box = dcl_find_type(used, "Lib", "Box");
    DclList found;
    if (CHECK(box && dcl_lookup(used, box, sv_from_cstr("method"), &found) && found.count == 1))
        CHECK(dcl_isolation(used, found.items[0]).kind == DCL_ISO_CALLER);
    for (uint32_t i = 0; i < dcl_table(used)->mods.count; i++) {
        const DclMod *m = dcl_table(used)->mods.items[i];
        if (!sv_eq_cstr(m->dcl->name, "Lib")) continue;
        static const char *const names[] = {"stay", "plainAsync"};
        for (size_t k = 0; k < 2; k++) {
            const Dcl *hit = NULL;
            for (uint32_t j = 0; j < m->files.count; j++) {
                for (uint32_t z = 0; z < m->files.items[j]->top.count; z++) {
                    if (sv_eq_cstr(m->files.items[j]->top.items[z]->name, names[k])) hit = m->files.items[j]->top.items[z];
                }
            }
            if (CHECK(hit != NULL)) CHECK(dcl_isolation(used, hit).kind == DCL_ISO_CALLER);
        }
    }
    one_test_cx_free(used);
    one_test_cx_free(made);
}

int main(int argc, char **argv) {
    if (!mkdtemp(folder)) return 1;
    if (argc > 1) {
        other_files(argv + 1, argc - 1);
        return check_done("module images of other files");
    }
    opaque_results();
    extended_arguments();
    unwritten_conformances();
    seen_by_objc();
    implied_conformances();
    nonisolated_nonsending_default();
    round_trip("plain", &(OneOptions){.language_mode = 6});
    round_trip("main actor", &(OneOptions){.language_mode = 6, .default_main_actor = true});
    round_trip("mode 5", &(OneOptions){.language_mode = 5});
    round_trip("evolution", &(OneOptions){.language_mode = 6, .evolution = true});
    round_trip("testable", &(OneOptions){.language_mode = 6, .testable = true});
    chain();
    packages();
    promises();
    wrong_images();
    return check_done("module images");
}
