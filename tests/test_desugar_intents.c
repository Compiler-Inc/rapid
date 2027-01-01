/* Tests of the AppIntents library's macros. The reference compiler expands the same programs and prints the expansions
 * (-dump-macro-expansions); both sets of declarations have to be equal as text. What the pass leaves has to compile
 * with the reference compiler, and one program runs before and after the pass and has to print the same. */

#include "desugar_macro_fixtures.h"
#include "macro_expand.h"

typedef enum Kind {
    SAME,           /* the expansions are equal, and the program compiles before and after */
    SAME_TEXT,      /* the expansions are equal; the program itself has errors, such as types that are no intent values */
    REFUSED,        /* `refuse` is a part of the reason */
    REFUSED_ALONE,  /* the same if the stage before, which decides what a `#if` leaves, has not run */
    BOTH_REFUSE,    /* that, and the reference compiler reports an error too */
} Kind;

typedef struct Case {
    Kind kind;
    const char *name;
    const char *src;    /* without the imports */
    const char *refuse;
} Case;

#define INTENT "static let title: LocalizedStringResource = \"x\"; init() {}; func perform() async throws -> some IntentResult { .result() }"
#define ENTITY "static let typeDisplayRepresentation: TypeDisplayRepresentation = \"x\"; var displayRepresentation: DisplayRepresentation { \"x\" }; init() {}"

static const Case k_cases[] = {
    { SAME, "union: access levels and places",
        "@UnionValue enum A { case text(String); case number(Int) }\n"
        "@UnionValue public enum B: Sendable { case text(String), number(Int) }\n"
        "@UnionValue internal enum C { case a(Bool) }\n"
        "@UnionValue fileprivate enum D { case a(Double) }\n"
        "@UnionValue private enum E { case a(Date) }\n"
        "@UnionValue() enum F { case a(URL) }\n"
        "@AppIntents.UnionValue enum G { case a(String) }\n"
        "struct Outer { @UnionValue enum In { case a(String) }; struct Deep { @UnionValue enum In: Sendable { case a(Int) } } }\n"
        "public struct Open { @UnionValue public enum In: Sendable { case a(Int) }; @UnionValue enum Not { case a(Int) }\n"
        "  struct Deep { @UnionValue enum In { case a(Int) } }; @UnionValue internal enum Int1 { case a(Int) }; @UnionValue fileprivate enum Fil { case a(Int) }\n"
        "  fileprivate struct Hid { @UnionValue fileprivate enum In { case a(Int) } }; public struct Two { @UnionValue enum In { case a(Int) } } }\n"
        "internal struct Int2 { @UnionValue enum In { case a(Int) } }; package struct Pack { @UnionValue enum In { case a(Int) } }\n"
        "open class Op { @UnionValue enum In { case a(Int) } }; nonisolated public struct Non { @UnionValue enum In { case a(Int) } }\n"
        "public actor Act { @UnionValue enum In { case a(Int) } }; public enum En { case z; @UnionValue enum In { case a(Int) } }\n"
        "internal extension Open { @UnionValue enum E1 { case a(Int) } }; fileprivate extension Open { @UnionValue enum E2 { case a(Int) } }\n"
        "extension Open { @UnionValue public enum E3: Sendable { case a(Int) }; @UnionValue enum E4 { case a(Int) } }\n"
        "extension Outer { @UnionValue enum Ext { case a(String) } }\n"
        "extension Outer.Deep { @UnionValue enum Ext { case a(String) } }\n"
        "struct Sub { @UnionValue fileprivate enum Hid { case a(String) } }\n"
        "private struct Priv { @UnionValue fileprivate enum Hid { case a(String) } }\n"
        "struct Gen<T> { @UnionValue enum In { case a(String) } }\n"
        "final class Cl { @UnionValue enum In { case a(String) } }\n", NULL },
    { SAME, "union: cases, labels and members",
        "@UnionValue enum A: Hashable, Sendable { case a(x: String), b(_: Int); case c(_ y: Bool); case d(in: Double) }\n"
        "@UnionValue enum B { case `default`(String); case `b`(Int); case self_(Double); case `self`(Bool) }\n"
        "@UnionValue enum C { case a(Int = 1); indirect case b(String = \"a\") }\n"
        "@UnionValue enum D { // comment\n"
        "  /// doc\n"
        "  case a(/* c */ String) // hi\n"
        "  case b(Int)\n"
        "  var asIntent: Int { 1 }; static func make() -> D { .a(\"\") }; struct K {}; init() { self = .b(1) }\n"
        "#if FOO\n"
        "  case d(Bool)\n"
        "  var y: Int { 2 }\n"
        "#endif\n"
        "}\n"
        "@UnionValue enum E { case a(String)\n"
        "  static let caseDisplayRepresentations: [E.Cases: DisplayRepresentation] = [.a: \"A\"]\n"
        "  static let typeDisplayRepresentation: TypeDisplayRepresentation = \"x\" }\n"
        "@frozen @UnionValue public enum F: Sendable { case a(String) }\n", NULL },
    { SAME, "union: names from types that are intent values",
        "@UnionValue enum A { case a([String]); case b(Int?); case c(Array<Int>); case d(Optional<Double>); case e(Date) }\n"
        "@UnionValue enum B { case a([[String]]); case b(Set<String>); case c(IntentFile); case d(URL?); case e(Foundation.Date) }\n"
        "@UnionValue enum C { case a(Swift.Int); case b(Swift.String); case c(Measurement<UnitLength>) }\n", NULL },
    { SAME_TEXT, "union: names from any other types",
        "struct low { struct inner {} }; struct P { struct Q {}; struct G<T> {} }; struct G<T> {}; struct G2<T, U> {}; struct _U {}\n"
        "@UnionValue enum A { case a(low); case b([low]); case c(low?); case d(low.inner); case e([low.inner]); case f(G<low>); case g(_U) }\n"
        "@UnionValue enum B { case a(G<Set<Int>>); case b(G<[Int]>); case c(Array<P.Q>); case d(Dictionary<String, Int>); case e(G2<Int,String>) }\n"
        "@UnionValue enum C { case a(G2<Int, G2<String, Bool>>); case b(G2<[Int], Double?>); case c(G<G<Int>>); case d(Array<Array<Int>>) }\n"
        "@UnionValue enum D { case a(Optional<Array<Int>>); case b(Array<Int?>); case c(Set<[Int]>); case d(Optional<G<Int>>); case e(Int?\?) }\n"
        "@UnionValue enum E { case a([String?]?); case b(G<G2<Int, Int>?>); case c([[String]?]); case d(Swift.Set<Int>); case e(Swift.Optional<Int>) }\n"
        "@UnionValue enum F { case a(P.G<Int>); case b(P.Q); case c(P.Q?); case d(F.B); case e(Self.B); struct B {} }\n"
        "@UnionValue enum H { case a(Swift.Array<Swift.Int>); case b(Array<[Int]?>); case c(Set<Int>?); case d([Set<Int>]) }\n"
        "@UnionValue enum I<T: Sendable> { case a(T); case b([T]) }\n", NULL },
    { SAME_TEXT, "union: availability",
        "@available(macOS 15, iOS 18, *) @UnionValue enum A1 { case a(String) }\n"
        "@available(macOS 26.4.1, *) @UnionValue enum A2 { case a(String) }\n"
        "@available(macOS 27.0.1, *) @UnionValue enum A3 { case a(String) }\n"
        "@available(macOS 27.1, iOS 27.2, watchOS 28, tvOS 29, visionOS 30, *) @UnionValue enum A4 { case a(String) }\n"
        "@available(iOS 28 , macOS 28.1.2,*) @UnionValue enum A5 { case a(String) }\n"
        "@available(macOS 28, *) @available(iOS 28, *) @UnionValue enum A6 { case a(String) }\n"
        "@available(macOS 28, *) @available(macOS 29, *) @available(macOS 27.5, *) @UnionValue enum A7 { case a(String) }\n"
        "@available(macOS, introduced: 28) @UnionValue enum A8 { case a(String) }\n"
        "@available(macOS, introduced: 28, deprecated: 29, message: \"a, unavailable\") @UnionValue enum A9 { case a(String) }\n"
        "@available(macOS, obsoleted: 30) @UnionValue enum B1 { case a(String) }\n"
        "@available(macOS, unavailable) @UnionValue enum B2 { case a(String) }\n"
        "@available(tvOS, unavailable) @available(iOS, unavailable) @UnionValue enum B3 { case a(String) }\n"
        "@available(watchOS, unavailable, message: \"no\") @UnionValue enum B4 { case a(String) }\n"
        "@available(*, deprecated, message: \"a, b\") @UnionValue enum B5 { case a(String) }\n"
        "@available(macOS 28, *) @available(*, deprecated) @available(*, noasync) @UnionValue enum B6 { case a(String) }\n"
        "@available(tvOS, unavailable) @available(*, unavailable) @available(iOS, unavailable) @UnionValue enum B7 { case a(String) }\n"
        "@available(macCatalyst 28, *) @available(anyAppleOS 28, *) @available(swift 6) @UnionValue enum B8 { case a(String) }\n"
        "@available(visionOS, unavailable) @available(macOS, unavailable) @available(watchOS, unavailable) @available(tvOS, unavailable)\n"
        "@available(iOS, unavailable) @available(macCatalyst, unavailable) @available(macOSApplicationExtension, unavailable)\n"
        "@available(iOS, unavailable) @UnionValue enum B9 { case a(String) }\n"
        "@available(macOS, unavailable) @available(macOS 28, *) @UnionValue enum C1 { case a(String) }\n"
        "@UnionValue @MainActor @available(iOS 028.10, *) // c\n"
        "enum C2 { case a(String) }\n"
        "@available(macOS 28, *) struct O { @UnionValue enum C3 { case a(String) } }\n", NULL },
    { SAME, "union: more availability and cases",
        "@available(macOS 28, *) @available(macOS, deprecated: 29) @available(iOS, introduced: 28) @UnionValue enum A { case a(Int) }\n"
        "@available(macOS 28.0.0, macCatalyst 29, *) @UnionValue enum B { case a(Array<Int>?) }\n"
        "@UnionValue enum C { @available(*, deprecated) case a(Int); case b(String) }\n"
        "@UnionValue enum D { case x(Int), y(String) ; case z(Bool) }\n", NULL },
    { SAME, "traits: more places",
        "@AppIntent(.tool) @available(macOS 27.4, *) @available(iOS 28, *) struct A: AppIntent { " INTENT " }\n"
        "public struct O {}\n"
        "@available(macOS 27.3, *) extension O { @AppIntent(.tool) struct B: AppIntent { " INTENT " } }\n"
        "@AppIntent(.tool /* c */) struct C: AppIntent { " INTENT " }\n", NULL },
    { SAME, "traits: how they are written",
        "@AppIntent(.tool) struct A1: AppIntent { " INTENT " }\n"
        "@AppIntent([.tool]) struct A2: AppIntent { " INTENT " }\n"
        "@AppIntent(AppIntentTraits.tool) struct A3: AppIntent { " INTENT " }\n"
        "@AppIntent([AppIntents.AppIntentTraits.tool]) struct A4: AppIntent { " INTENT " }\n"
        "@AppIntents.AppIntent(.tool,) struct A5: AppIntent { " INTENT " }\n"
        "@AppEntity(.generable) struct B1: AppEntity { " ENTITY " }\n"
        "@AppEntity([.generable,]) struct B2: TransientAppEntity { " ENTITY " }\n"
        "@AppEntity(AppEntityTraits.generable) struct B3 { " ENTITY " }\n", NULL },
    { SAME, "traits: places and availability",
        "@AppIntent(.tool) final class A1: AppIntent { " INTENT " }\n"
        "@AppIntent(.tool) private struct A2: AppIntent { " INTENT " }\n"
        "@AppIntent(.tool) nonisolated public struct A3: AppIntent { public static let title: LocalizedStringResource = \"x\"; public init() {}\n"
        "  public func perform() async throws -> some IntentResult { .result() } }\n"
        "struct O { @AppIntent(.tool) struct A4: AppIntent { " INTENT " }; fileprivate struct P { @AppIntent(.tool) struct A5: AppIntent { " INTENT " } } }\n"
        "extension O { @AppIntent(.tool) fileprivate struct A6: AppIntent { " INTENT " } }\n"
        "@available(macOS 27.4, *) @AppIntent(.tool) struct A7: AppIntent { " INTENT " }\n"
        "@AppIntent(.tool) @available(tvOS, unavailable) @available(watchOS, unavailable) struct A8: AppIntent { " INTENT " }\n"
        "@available(*, deprecated, message: \"m\") @AppIntent(.tool) struct A9: AppIntent { " INTENT " }\n"
        "@available(macOS 27.3, *) struct Q { @AppEntity(.generable) struct B1 { " ENTITY " } }\n", NULL },
    { SAME, "traits: conformances that are there already",
        "protocol Plain {}\n"
        "@AppIntent(.tool) struct A1: AppIntent, Plain, Sendable { " INTENT " }\n"
        "@AppIntent(.tool) struct A2: ToolIntent { " INTENT " }\n"
        "@AppIntent(.tool) struct A3: AppIntents.ToolIntent { " INTENT " }\n"
        "@AppIntent(.tool) struct A4: AppIntent { " INTENT " }\n"
        "extension A4: ToolIntent {}\n"
        "@AppIntent(.tool) struct A5: Plain & ToolIntent { " INTENT " }\n"
        "struct O { @AppIntent(.tool) struct A6: AppIntent { " INTENT " }; struct A7 {} }\n"
        "extension O.A6: ToolIntent {}\n"
        "@AppIntent(.tool) struct A7: AppIntent { " INTENT " }\n"
        "extension A7: Plain {}\n"
        "#if os(macOS)\n"
        "@AppIntent(.tool) struct A8: AppIntent { " INTENT " }\n"
        "extension A8: ToolIntent {}\n"
        "#endif\n"
        "@AppEntity(.generable) struct B1: GenerableEntity { " ENTITY " }\n", NULL },
    { SAME_TEXT, "traits: conformances that come with another protocol",
        "protocol Later: GenerableEntity {}; protocol MyTool: ToolIntent {}\n"
        "@AppEntity(.generable) struct B1: Later { " ENTITY " }\n"
        "@AppIntent(.tool) struct A1: MyTool { " INTENT " }\n"
        "@AppIntent(.tool) struct A2: @unchecked Sendable {}\n"
        "@AppIntent(.tool) struct A3: ~Copyable {}\n", NULL },

    { BOTH_REFUSE, "union: a struct", "@UnionValue struct A { var a: Int }\n", "needs an enum" },
    { BOTH_REFUSE, "union: no case", "@UnionValue enum A {}\n", "at least one case" },
    { BOTH_REFUSE, "union: a case without a value", "@UnionValue enum A { case a(String); case b }\n", "exactly one associated value" },
    { BOTH_REFUSE, "union: two values", "@UnionValue enum A { case a(String, Int) }\n", "exactly one associated value" },
    { BOTH_REFUSE, "union: one type twice", "@UnionValue enum A { case a(String); case b(String) }\n", "a type of its own" },
    { BOTH_REFUSE, "union: one name twice", "@UnionValue enum A { case a([Int]); case b(Array<Int>) }\n", "a type of its own" },
    { BOTH_REFUSE, "union: a dictionary", "@UnionValue enum A { case a([String: Int]) }\n", "no valid name" },
    { BOTH_REFUSE, "union: a tuple", "@UnionValue enum A { case a((Int, String)) }\n", "no valid name" },
    { BOTH_REFUSE, "union: any", "@UnionValue enum A { case a(any Sendable) }\n", "no valid name" },
    { BOTH_REFUSE, "union: a function", "@UnionValue enum A { case a(() -> Void) }\n", "no valid name" },
    { REFUSED, "union: a type in a generic one", "struct G<T> { struct I {} }\n@UnionValue enum A { case a(G<Int>.I) }\n", "no valid name" },
    { BOTH_REFUSE, "union: nonisolated", "@UnionValue nonisolated enum A { case a(Int) }\n", "modifier besides" },
    { BOTH_REFUSE, "union: indirect", "@UnionValue indirect enum A { case a(Int) }\n", "modifier besides" },
    { BOTH_REFUSE, "union: package", "@UnionValue package enum A { case a(Int) }\n", "'package'" },
    { BOTH_REFUSE, "union: private in a type", "struct O { @UnionValue private enum A { case a(Int) } }\n", "private type in a type" },
    { BOTH_REFUSE, "union: in a private type", "private struct O { @UnionValue enum A { case a(Int) } }\n", "in a private type" },
    { BOTH_REFUSE, "union: public in a type that is not", "struct O { @UnionValue public enum A: Sendable { case a(Int) } }\n", "a type that is not public" },
    { BOTH_REFUSE, "union: in a public extension", "public struct O {}\npublic extension O { @UnionValue enum A: Sendable { case a(Int) } }\n", "from an extension" },
    { REFUSED, "union: a module selector", "@UnionValue enum A { case a(Foundation::Date) }\n", "no valid name" },
    { BOTH_REFUSE, "union: attached twice", "@UnionValue @UnionValue enum A { case a(Int) }\n", "attached twice" },
    { BOTH_REFUSE, "union: a member of an array type", "@UnionValue enum A { case a([Int].Element) }\n", "no valid name" },
    { BOTH_REFUSE, "union: a module selector in front", "@UnionValue enum A { case a(Swift::Int) }\n", "no valid name" },
    { REFUSED, "union: a member of a generic type", "@UnionValue enum A { case a(Array<String>.Element) }\n", "no valid name" },
    { BOTH_REFUSE, "union: local", "func f() { @UnionValue enum A { case a(Int) } }\n", "local" },
    { BOTH_REFUSE, "union: own conformance", "@UnionValue enum A: AppUnionValue { case a(Int) }\n", "states one of the conformances" },
    { BOTH_REFUSE, "union: own extension", "@UnionValue enum A { case a(Int) }\nextension A: _IntentValueRepresentable {}\n", "states one of the conformances" },
    { BOTH_REFUSE, "union: own cases", "@UnionValue enum A { case a(Int); enum Cases {} }\n", "its own member 'Cases'" },
    { BOTH_REFUSE, "union: own resolver", "@UnionValue enum A { case a(Int); struct IntResolver {} }\n", "its own member 'IntResolver'" },
    { BOTH_REFUSE, "union: own property", "@UnionValue enum A { case a(Int); var asIntentValue: Int { 1 } }\n", "its own member 'asIntentValue'" },
    { REFUSED_ALONE, "union: a condition around a case", "@UnionValue enum A { case a(Int)\n#if DEBUG\n case b(String)\n#endif\n}\n", "in a '#if'" },
    { REFUSED_ALONE, "union: a condition around the type", "#if DEBUG\n@UnionValue enum A { case a(Int) }\n#endif\n", "in a '#if'" },
    { REFUSED, "union: a name in backticks", "@UnionValue enum `A` { case a(Int) }\n", "backticks" },
    { REFUSED, "union: a comment in the availability", "@available(macOS 28 /* , */, *) @UnionValue enum A { case a(Int) }\n", "unusual way" },

    { REFUSED, "schema: intent", "@AppIntent(schema: .photos.search) struct A {}\n", "'@AppIntent(schema:)' adds what a table" },
    { REFUSED, "schema: entity", "@AppEntity(schema: .photos.asset) struct A {}\n", "'@AppEntity(schema:)' adds what a table" },
    { REFUSED, "schema: enum", "@AppEnum(schema: .photos.assetType) enum A: String { case photo }\n", "'@AppEnum(schema:)' adds what a table" },
    { REFUSED, "schema: with a trait", "@AppIntent(.tool, schema: .photos.search) struct A {}\n", "'@AppIntent(schema:)' adds what a table" },
    { REFUSED, "schema: older intent", "@AssistantIntent(schema: .photos.search) struct A {}\n", "'@AssistantIntent(schema:)' adds what a table" },
    { REFUSED, "schema: older entity", "@AssistantEntity(schema: .photos.asset) struct A {}\n", "'@AssistantEntity(schema:)' adds what a table" },
    { REFUSED, "schema: older enum", "@AssistantEnum(schema: .photos.assetType) enum A: String { case photo }\n", "'@AssistantEnum(schema:)' adds what a table" },
    { BOTH_REFUSE, "traits: attached twice", "@AppIntent(.tool) @AppIntent(.tool) struct A: AppIntent { " INTENT " }\n", "attached twice" },
    { BOTH_REFUSE, "traits: a module selector", "@AppIntent(AppIntents::AppIntentTraits.tool) struct A: AppIntent { " INTENT " }\n", "needs its trait written as" },
    { BOTH_REFUSE, "traits: in backticks", "@AppIntent(.`tool`) struct A: AppIntent { " INTENT " }\n", "needs its trait written as" },
    { BOTH_REFUSE, "traits: through self", "@AppIntent(AppIntentTraits.self.tool) struct A: AppIntent { " INTENT " }\n", "needs its trait written as" },
    { BOTH_REFUSE, "traits: none", "@AppIntent([]) struct A: AppIntent { " INTENT " }\n", "needs its trait written as '.tool'" },
    { BOTH_REFUSE, "traits: twice", "@AppIntent([.tool, .tool]) struct A: AppIntent { " INTENT " }\n", "needs its trait written as" },
    { BOTH_REFUSE, "traits: a variable", "let mine = AppIntentTraits.tool\n@AppIntent(mine) struct A: AppIntent { " INTENT " }\n", "needs its trait written as" },
    { BOTH_REFUSE, "traits: in parentheses", "@AppIntent((.tool)) struct A: AppIntent { " INTENT " }\n", "needs its trait written as" },
    { BOTH_REFUSE, "traits: no argument", "@AppEntity() struct A {}\n", "needs its trait written as '.generable'" },
    { BOTH_REFUSE, "traits: the wrong one", "@AppIntent(.generable) struct A: AppIntent { " INTENT " }\n", "needs its trait written as" },
    { BOTH_REFUSE, "traits: an enum", "@AppEntity(.generable) enum A {}\n", "needs a struct or class" },
    { BOTH_REFUSE, "traits: an actor", "@AppIntent(.tool) actor A {}\n", "needs a struct or class" },
    { BOTH_REFUSE, "traits: private in a type", "struct O { @AppIntent(.tool) private struct A: AppIntent { " INTENT " } }\n", "private in a type" },
    { REFUSED, "traits: an alias", "typealias T = ToolIntent\n@AppIntent(.tool) struct A: T { " INTENT " }\n", "may be a 'ToolIntent' already" },
    { REFUSED, "traits: a superclass", "class B {}\n@AppIntent(.tool) final class A: B {}\n", "may be a 'ToolIntent' already" },
    { REFUSED, "traits: a protocol from elsewhere", "@AppIntent(.tool) struct A: Elsewhere {}\n", "may be a 'ToolIntent' already" },
    { REFUSED_ALONE, "traits: an extension in a condition", "@AppIntent(.tool) struct A {}\n#if DEBUG\nextension A: ToolIntent {}\n#endif\n", "may be a 'ToolIntent' already" },
};

static const char k_program[] =
    "import AppIntents\n"
    "import Foundation\n"
    "@UnionValue enum Item: Sendable { case text(String); case numbers([Int]); case `default`(value: Double); case maybe(Bool?) }\n"
    "public struct Box { @UnionValue public enum In: Sendable { case one(Int), two(_ s: String) } }\n"
    "@AppIntent(.tool) struct Do: AppIntent { " INTENT " }\n"
    "@AppIntent(.tool) struct Has: ToolIntent { " INTENT " }\n"
    "struct Plain: AppIntent { " INTENT " }\n"
    "@AppEntity([.generable]) struct Thing { " ENTITY " }\n"
    "func cases<T: AppUnionValue>(_ t: T.Type) -> [String] { T.Cases.allCases.map { \"\\($0.rawValue)\" }.sorted() }\n"
    "func same<T: AppUnionValueCasesProviding>(_ t: T.Type) -> String { \"\\(T.UnionValue.self)\" }\n"
    "@main struct Main { static func main() async throws {\n"
    "  print(Item.allIntentValueTypes, Box.In.allIntentValueTypes)\n"
    "  for i in [Item.text(\"a\"), .numbers([1, 2]), .default(value: 1.5), .maybe(nil), .maybe(true)] { print(i, i.asIntentValue) }\n"
    "  for i in [Box.In.one(1), .two(\"b\")] { print(i, i.asIntentValue) }\n"
    "  print(cases(Item.self), cases(Box.In.self), same(Item.Cases.self), same(Box.In.Cases.self))\n"
    "  print(type(of: Item.defaultResolverSpecification), Item.ItemCases(rawValue: \"default\") as Any, Item.Cases.self)\n"
    "  print((Do() as any AppIntent) is any ToolIntent, (Has() as any AppIntent) is any ToolIntent, (Plain() as any AppIntent) is any ToolIntent)\n"
    "  print((Thing() as Any) is any GenerableEntity)\n"
    "} }\n";

static int g_mode; /* language mode of this process: 5 or 6 */

/* Only for directories that this program made with mkdtemp. */
static void remove_dir(const char *dir) {
    const char *argv[] = { "rm", "-rf", dir, NULL };
    ds_run_program(argv, "/dev/null", "/dev/null", 20);
}

/* ---- The reference compiler ---- */

typedef struct Built {
    char *output;       /* what the compiler printed, then what the program did */
    bool compiled, ran;
} Built;

/* Checks a program and dumps its expansions, or builds and runs it. */
static Built reference(Arena *a, const char *src, bool run) {
    char dir[] = "/tmp/ds_intents.XXXXXX", file[80], out[80], err[80], exe[80];
    Built b = {0};
    if (!mkdtemp(dir)) return b;
    snprintf(file, sizeof(file), "%s/te.swift", dir);
    snprintf(out, sizeof(out), "%s/out", dir);
    snprintf(err, sizeof(err), "%s/err", dir);
    snprintf(exe, sizeof(exe), "%s/te", dir);
    ds_write_all(file, src, strlen(src));
    const char *argv[16] = { "swiftc", "-swift-version", g_mode == 5 ? "5" : "6", "-parse-as-library", "-suppress-warnings",
                             "-package-name", "pk", "-module-name", "te", file };
    uint32_t n = 10;
    if (run) {
        argv[n++] = "-o";
        argv[n++] = exe;
    } else {
        argv[n++] = "-typecheck";
        argv[n++] = "-Xfrontend";
        argv[n++] = "-dump-macro-expansions";
    }
    b.compiled = ds_run_program(argv, out, err, 100) == 0;
    DsText o = ds_read_all(out), e = ds_read_all(err), r = {0};
    if (b.compiled && run) {
        const char *args[] = { exe, NULL };
        b.ran = ds_run_program(args, out, err, 20) == 0;
        r = ds_read_all(out);
    }
    const size_t size = o.len + e.len + r.len + 1;
    b.output = (char *)arena_alloc(a, size, 1);
    snprintf(b.output, size, "%s%s%s", o.ptr, e.ptr, r.ptr ? r.ptr : "");
    free(o.ptr);
    free(e.ptr);
    free(r.ptr);
    remove_dir(dir);
    return b;
}

static bool show_error(const char *what, const char *output) {
    const char *error = strstr(output, "error:");
    while (error && error > output && error[-1] != '\n') error--;
    return ds_fail(what, error ? error : output, 8);
}

/* ---- Declarations as text ---- */

typedef struct Texts {
    DsCtx *c;
    DsVec list;
    const char *why;
} Texts;

/* Without white space. `_:` in front of a value says that there is no label. */
static char *plain(Arena *a, const char *text) {
    char *out = (char *)arena_alloc(a, strlen(text) + 1, 1);
    size_t n = 0;
    for (const char *p = text; *p; p++) {
        if (strchr(" \t\n", *p)) continue;
        if (strncmp(p, "_: ", 3) == 0 && n > 0 && out[n - 1] == '(') p += 2;
        else out[n++] = *p;
    }
    out[n] = '\0';
    return out;
}

static void add_decls(Texts *t, AstDecl *const *decls, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const DsPrintOptions o = {0};
        const char *text = ds_print_decl(t->c->arena, decls[i], &o, &t->why);
        if (text) ds_push(t->c, &t->list, plain(t->c->arena, text));
    }
}

/* The expansions in a dump: `@__swiftmacro_...`, a line, the text, a line. */
static bool read_dump(Texts *t, const char *dump) {
    static const char k_line[] = "------------------------------\n";
    Arena *a = t->c->arena;
    for (const char *p = dump; (p = strstr(p, "@__swiftmacro_")) != NULL;) {
        const char *text = strstr(p, k_line);
        const char *end = text ? strstr(text + sizeof(k_line) - 1, k_line) : NULL;
        if (!end) return true;
        text += sizeof(k_line) - 1;
        p = end;
        const size_t size = (size_t)(end - text) + 1;
        char *src = (char *)arena_alloc(a, size, 1);
        memcpy(src, text, size - 1);
        src[size - 1] = '\0';
        SourceFile *sf = ds_parse_or_report(a, src, "an expansion of the reference compiler");
        if (!sf) return ds_fail("it is", src, 40);
        add_decls(t, sf->decls, sf->decl_count);
    }
    return true;
}

static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static bool compare(Texts *ours, Texts *theirs) {
    static const char *const k_sides[] = { "ours", "the reference compiler's" };
    uint32_t i = 0, j = 0, wrong = 0;
    if (ours->list.count) qsort(ours->list.items, ours->list.count, sizeof(void *), by_text);
    if (theirs->list.count) qsort(theirs->list.items, theirs->list.count, sizeof(void *), by_text);
    while (i < ours->list.count || j < theirs->list.count) {
        const char *a = i < ours->list.count ? (const char *)ours->list.items[i] : NULL;
        const char *b = j < theirs->list.count ? (const char *)theirs->list.items[j] : NULL;
        const int order = !a ? 1 : !b ? -1 : strcmp(a, b);
        if (order != 0 && wrong++ < 6) printf("  only in %s: %.1200s\n", k_sides[order > 0], order < 0 ? a : b);
        i += order <= 0;
        j += order >= 0;
    }
    return wrong == 0;
}

/* ---- Cases ---- */

/* Runs the pass; *added is the place of the first declaration that it adds to the file. */
static bool expand(DsCtx *c, SourceFile *sf, const char *src, bool alone, uint32_t *added) {
    MacroConfig cfg;
    MacroExpandResult r;
    macro_config_init_defaults(&cfg);
    cfg.module_name = "te";
    cfg.swift_major = g_mode;
    if (!alone) macro_expand_file(c->arena, sf, &cfg, &r);
    c->swift_major = g_mode;
    c->source = sv_from_cstr(src);
    *added = sf->decl_count;
    return ds_test_macros(c, sf);
}

static bool check_refusal(const Case *t, const DsCtx *c, const char *src, Arena *a) {
    bool found = false;
    for (uint32_t i = 0; i < c->refusal_count; i++) found |= strstr(c->refusals[i].why, t->refuse) != NULL;
    for (uint32_t i = 0; !found && i < c->refusal_count; i++) printf("  refused for another reason: %s\n", c->refusals[i].why);
    if (c->refusal_count == 0) printf("  nothing was refused\n");
    if (found && c->rewrites > 0) found = ds_fail("something was rewritten all the same", "", 0);
    if (!found || t->kind != BOTH_REFUSE) return found;
    const Built b = reference(a, src, false);
    return !b.compiled || ds_fail("the reference compiler accepts the program", "", 0);
}

static bool check_same(const Case *t, DsCtx *c, SourceFile *sf, uint32_t added, const char *src, uint32_t *count) {
    Texts ours = { .c = c }, theirs = { .c = c };
    add_decls(&ours, sf->decls + added, sf->decl_count - added);
    const char *why = NULL;
    const char *text = ds_print_file(c->arena, sf, NULL, &why);
    if (ours.why || !text) return ds_fail("cannot be printed:", ours.why ? ours.why : why, 2);
    if (strstr(text, "@UnionValue") || strstr(text, "@AppI") || strstr(text, "@AppE")) return ds_fail("an attribute is left", text, 40);
    const Built b = reference(c->arena, src, false);
    if (t->kind == SAME && !b.compiled) return show_error("the reference compiler reports an error:", b.output);
    if (!read_dump(&theirs, b.output) || !compare(&ours, &theirs)) return false;
    *count = theirs.list.count;
    if (*count == 0) return ds_fail("the reference compiler expanded nothing", b.output, 10);
    if (t->kind != SAME) return true;
    const Built after = reference(c->arena, text, false);
    return after.compiled || show_error("the result does not compile:", after.output);
}

static bool run_case(const Case *t) {
    Arena arena;
    arena_init(&arena, 1 << 20);
    const size_t size = strlen(t->src) + 64;
    char *src = (char *)arena_alloc(&arena, size, 1);
    snprintf(src, size, "import AppIntents\nimport Foundation\n%s", t->src);
    SourceFile *sf = ds_parse_or_report(&arena, src, "the program");
    bool ok = sf != NULL;
    uint32_t count = 0, added = 0;
    if (ok) {
        DsCtx c;
        ds_init(&c, &arena, ds_facts_from_files(&arena, &sf, 1));
        const bool done = expand(&c, sf, src, t->kind == REFUSED_ALONE, &added);
        if (t->refuse) {
            ok = !done && check_refusal(t, &c, src, &arena);
        } else {
            for (uint32_t i = 0; i < c.refusal_count; i++) printf("  refused in line %u: %s\n", c.refusals[i].loc.line, c.refusals[i].why);
            ok = done && check_same(t, &c, sf, added, src, &count);
        }
    }
    printf("%s %s (mode %d)", ok ? "ok  " : "FAIL", t->name, g_mode);
    if (count) printf(": %u extensions are equal", count);
    printf("\n");
    arena_free(&arena);
    return ok;
}

static bool run_program(void) {
    Arena arena;
    arena_init(&arena, 1 << 20);
    SourceFile *sf = ds_parse_or_report(&arena, k_program, "the program");
    DsCtx c;
    ds_init(&c, &arena, ds_facts_from_files(&arena, &sf, 1));
    uint32_t added;
    const char *why = NULL;
    bool ok = sf && expand(&c, sf, k_program, false, &added);
    for (uint32_t i = 0; i < c.refusal_count; i++) printf("  refused: %s\n", c.refusals[i].why);
    const char *text = ok ? ds_print_file(&arena, sf, NULL, &why) : NULL;
    if (text) {
        const Built before = reference(&arena, k_program, true), after = reference(&arena, text, true);
        if (!before.ran) ok = show_error("the program does not run:", before.output);
        else if (!after.ran) ok = show_error("the result does not run:", after.output);
        else if (strcmp(before.output, after.output) != 0) {
            ds_print_difference(before.output, after.output);
            ok = false;
        }
        ok &= strstr(before.output, "[\"default\", \"maybe\", \"numbers\", \"text\"]") != NULL;
        ok &= strstr(before.output, "true true false\ntrue\n") != NULL;
        if (!ok) printf("%s", before.output);
    }
    ok &= text != NULL;
    printf("%s a program prints the same before and after (mode %d)\n", ok ? "ok  " : "FAIL", g_mode);
    arena_free(&arena);
    return ok;
}

/* Every case runs in its own process, a few at a time, and prints its report at once at the end. */
int main(int argc, char **argv) {
    const uint32_t count = DS_COUNT(k_cases);
    uint32_t failed = 0, cases = 0, running = 0;
    const uint32_t all = 2 * (count + 1); /* every case and the program, in both modes */
    for (uint32_t i = 0; i < all || running > 0;) {
        if (i < all && running < DS_PARALLEL) {
            const uint32_t k = i / 2;
            g_mode = i++ % 2 ? 5 : 6;
            const char *name = k < count ? k_cases[k].name : "program";
            if (argc > 1 && !strstr(name, argv[1])) continue;
            fflush(NULL);
            const pid_t pid = fork();
            if (pid == 0) {
                static char buffer[1 << 20];
                setvbuf(stdout, buffer, _IOFBF, sizeof(buffer));
                const bool ok = k < count ? run_case(&k_cases[k]) : run_program();
                fflush(NULL);
                _exit(ok ? 0 : 1);
            }
            if (pid < 0) return 1;
            cases++;
            running++;
            continue;
        }
        int status = 0;
        if (wait(&status) < 0) break;
        running--;
        if (WIFSIGNALED(status)) printf("FAIL a case was killed by signal %d\n", WTERMSIG(status));
        failed += status != 0;
    }
    printf("SUMMARY intents: %u runs, %u passed, %u failed\n", cases, cases - failed, failed);
    return failed > 0;
}
