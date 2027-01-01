/* Tests of the smaller macros. The reference compiler expands the same programs and prints the expansions
 * (-dump-macro-expansions); both sets have to be equal. The program after the pass has to compile, and where it prints
 * something, it has to print the same as before. */

#include "desugar_macro_fixtures.h"
#include "macro_expand.h"

typedef struct Case {
    const char *name;
    const char *src;
    const char *refuse;     /* a part of the reason, if it has to be refused; nothing is compared then */
    bool runs;              /* it prints something */
    const char *target;     /* another version of the system than macOS 27 */
    const char *impl;       /* what a type checker says every macro in it is implemented by */
} Case;

static const Case k_cases[] = {
    { .name = "resolvable: access levels, labels, effects and types",
      .src =
        "import Distributed\n"
        "public typealias LS = LocalTestingDistributedActorSystem\n"
        "@Resolvable\n"
        "protocol A1: DistributedActor where ActorSystem: DistributedActorSystem<any Codable> {\n"
        "  distributed func hi(name: String) -> String\n"
        "}\n"
        "@Resolvable\n"
        "public protocol A2: DistributedActor where ActorSystem == LocalTestingDistributedActorSystem {\n"
        "  distributed func a()\n"
        "  distributed func b(_ x: Int, y z: String) async throws -> Int\n"
        "  distributed func c(x: Int) async\n"
        "  distributed func d(x: Int) throws -> [Int]\n"
        "  distributed var v: Int { get }\n"
        "  distributed var w: [String: Int?] { get async throws }\n"
        "  func local(x: Int)\n"
        "  nonisolated var lv: Int { get }\n"
        "}\n"
        "@Resolvable\n"
        "package protocol A3: DistributedActor, Sendable where ActorSystem: DistributedActorSystem<any Codable> {\n"
        "  /// doc\n"
        "  distributed func g<T: Codable & Sendable>(t: T) -> T where T: Equatable\n"
        "  distributed func opt(x: Int?) -> String? // trailing\n"
        "  /* c */ func plain() async\n"
        "}\n"
        "@Resolvable\n"
        "internal protocol A4: DistributedActor where ActorSystem: DistributedActorSystem<any Codable> {\n"
        "}\n"
        "@Resolvable\n"
        "fileprivate protocol A5: DistributedActor where ActorSystem: DistributedActorSystem<any Codable> { distributed func hi() }\n"
        "@Resolvable\n"
        "fileprivate protocol A6: DistributedActor where ActorSystem == LS { distributed func hi() }\n"
        "@Resolvable\n"
        "private protocol A7: DistributedActor where ActorSystem: DistributedActorSystem<any Codable> { }\n"
        "@Resolvable\n"
        "internal protocol A8: DistributedActor where ActorSystem == LS { static func x(); distributed func hi() }\n"
        "@Resolvable\n"
        "public protocol A9: DistributedActor where ActorSystem == LS { distributed func hi() }\n"
        "@Distributed.Resolvable\n"
        "protocol A10: DistributedActor where ActorSystem == Distributed.LocalTestingDistributedActorSystem { distributed func hi() }\n" },
    { .name = "resolvable: the forms of the requirement for the actor system",
      .src =
        "import Distributed\n"
        "typealias LS = LocalTestingDistributedActorSystem\n"
        "@Resolvable\n"
        "protocol A1: DistributedActor where Self.ActorSystem == LS { distributed func hi() }\n"
        "@Resolvable\n"
        "protocol A2: DistributedActor where LS == ActorSystem { distributed func hi() }\n"
        "@Resolvable\n"
        "protocol A3: A1 { distributed func more() }\n"
        "@Resolvable\n"
        "protocol A4: A1 where ActorSystem == LS { distributed func more() }\n"
        "@Resolvable\n"
        "protocol A5 where Self: DistributedActor, ActorSystem == LS { distributed func hi() }\n"
        "@Resolvable\n"
        "protocol A6: DistributedActor where ActorSystem == LS, ID == LocalTestingActorID { distributed func ho() }\n"
        "@Resolvable\n"
        "protocol A7: DistributedActor where ActorSystem: DistributedActorSystem<any Codable> & Sendable { distributed func ho() }\n"
        "@Resolvable\n"
        "protocol A8: DistributedActor where ActorSystem == LS, SerializationRequirement == any Codable { distributed func hi() }\n"
        "@Resolvable\n"
        "protocol A9: DistributedActor where Self: Sendable, ActorSystem == LS { distributed func hi() }\n"
        "@Resolvable\n"
        "protocol A10<ActorSystem>: DistributedActor where ActorSystem: DistributedActorSystem<any Codable> { distributed func a() }\n"
        "@Resolvable\n"
        "protocol A11: DistributedActor where ActorSystem == LS { typealias Z = Int }\n" },
    { .name = "resolvable: requirements of other kinds",
      .src =
        "import Distributed\n"
        "typealias LS = LocalTestingDistributedActorSystem\n"
        "@Resolvable\n"
        "protocol A1: DistributedActor where ActorSystem == LS {\n"
        "  typealias X = Int\n"
        "  nonisolated var a: Int { get set }\n"
        "  static var b: Int { get set }\n"
        "  nonisolated var c: String { set get }\n"
        "  nonisolated var v: Int { get }\n"
        "  var f: Int { get async }\n"
        "  var g: Int { get throws }\n"
        "  @MainActor var i: Int { get }\n"
        "  nonisolated func nf(x: inout Int, _ y: @escaping (Int) -> Void, z: Int...) -> (Int, String)\n"
        "  distributed var `in`: Int { get }\n"
        "  distributed func `for`(`while` x: X) -> X\n"
        "  @discardableResult distributed func disc() -> Int\n"
        "  distributed func thr() throws(CancellationError)\n"
        "}\n"
        "@Resolvable\n"
        "protocol A2: DistributedActor, AnyObject where ActorSystem == LS {\n"
        "  nonisolated static func ==(a: Self, b: Self) -> Bool\n"
        "  distributed func q(_ a: some Codable & Sendable) async -> (Int)\n"
        "}\n"
        "@Resolvable\n"
        "protocol A3: DistributedActor where ActorSystem == LS {\n"
        "  distributed func hi(a: Int, b c: String, _ d: [Int]) async throws -> [String: Int?]\n"
        "  nonisolated func t(_ x: @autoclosure () -> Int, y: inout Int, z: borrowing String, w: sending Int)\n"
        "  nonisolated func u(_ x: () throws -> Int) rethrows\n"
        "  @MainActor func u() async\n"
        "}\n"
        "@Resolvable\n"
        "protocol A4: DistributedActor where ActorSystem == LS {\n"
        "#if DEBUG\n"
        "  distributed func one()\n"
        "#else\n"
        "  distributed func other()\n"
        "#endif\n"
        "}\n" },
    { .name = "resolvable: associated types",
      .src =
        "import Distributed\n"
        "typealias LS = LocalTestingDistributedActorSystem\n"
        "@Resolvable\n"
        "public protocol A1<T, U>: DistributedActor where ActorSystem: DistributedActorSystem<any Codable> {\n"
        "  associatedtype T: Codable & Sendable\n"
        "  associatedtype U: Codable & Sendable\n"
        "  distributed func hi(t: T, u: U)\n"
        "}\n"
        "@Resolvable\n"
        "protocol A2<U, T>: DistributedActor where ActorSystem: DistributedActorSystem<any Codable> {\n"
        "  associatedtype T: Codable & Sendable\n"
        "  associatedtype U: Codable & Sendable\n"
        "  distributed func hi(t: T, u: U)\n"
        "}\n"
        "@Resolvable\n"
        "protocol A3<T>: DistributedActor where ActorSystem == LS { associatedtype T: Codable & Sendable; distributed func hi(t: T) }\n"
        "@Resolvable\n"
        "protocol A4<T>: DistributedActor where ActorSystem == LS { associatedtype T; distributed func hi() }\n"
        "@Resolvable\n"
        "protocol A5<ActorSystem, T>: DistributedActor where ActorSystem: DistributedActorSystem<any Codable> {\n"
        "  associatedtype T: Codable & Sendable\n"
        "  distributed func hi(t: T)\n"
        "}\n"
        "@Resolvable\n"
        "protocol A6<T, ActorSystem>: DistributedActor where ActorSystem: DistributedActorSystem<any Codable> {\n"
        "  associatedtype T: Codable & Sendable\n"
        "  distributed func hi(t: T)\n"
        "}\n" },
    { .name = "resolvable: attributes and availability",
      .src =
        "import Distributed\n"
        "@available(macOS 15.0, *) typealias LS = LocalTestingDistributedActorSystem\n"
        "@Resolvable @available(macOS 15, *)\n"
        "protocol A1: DistributedActor where ActorSystem == LS { distributed func hi() }\n"
        "@available(macOS 15, *) @Resolvable\n"
        "protocol A2: DistributedActor where ActorSystem == LS { @available(macOS 16, *) distributed func hi() }\n"
        "@Resolvable\n"
        "@available(macOS 15, *) @available(iOS 17, *)\n"
        "protocol A3: DistributedActor, Sendable where ActorSystem == LS {\n"
        "  distributed func a()\n"
        "  @available(*, deprecated) distributed func n()\n"
        "}\n"
        "/// doc\n"
        "@Resolvable\n"
        "@available(macOS 15, *)\n"
        "@preconcurrency\n"
        "protocol A4: DistributedActor where ActorSystem == LS { distributed func a() }\n",
      .target = "arm64-apple-macos14.0" },
    { .name = "resolvable: calls of a remote actor",
      .src =
        "import Distributed\n"
        "struct Lost: Error {}\n"
        "struct Call: DistributedTargetInvocationEncoder {\n"
        "  typealias SerializationRequirement = any Codable\n"
        "  var parts: [String] = []\n"
        "  mutating func recordGenericSubstitution<T>(_ type: T.Type) throws { parts.append(\"a type\") }\n"
        "  mutating func recordArgument<V: Codable>(_ argument: RemoteCallArgument<V>) throws { parts.append(\"\\(argument.label ?? \"_\"): \\(argument.value)\") }\n"
        "  mutating func recordReturnType<R: Codable>(_ type: R.Type) throws { parts.append(\"-> \\(type)\") }\n"
        "  mutating func recordErrorType<E: Error>(_ type: E.Type) throws { parts.append(\"throws \\(type)\") }\n"
        "  mutating func doneRecording() throws { parts.append(\"done\") }\n"
        "}\n"
        "struct Received: DistributedTargetInvocationDecoder {\n"
        "  typealias SerializationRequirement = any Codable\n"
        "  mutating func decodeGenericSubstitutions() throws -> [Any.Type] { [] }\n"
        "  mutating func decodeNextArgument<A: Codable>() throws -> A { throw Lost() }\n"
        "  mutating func decodeReturnType() throws -> Any.Type? { nil }\n"
        "  mutating func decodeErrorType() throws -> Any.Type? { nil }\n"
        "}\n"
        "struct Answer: DistributedTargetInvocationResultHandler {\n"
        "  typealias SerializationRequirement = any Codable\n"
        "  func onReturn<S: Codable>(value: S) async throws {}\n"
        "  func onReturnVoid() async throws {}\n"
        "  func onThrow<E: Error>(error: E) async throws {}\n"
        "}\n"
        "final class Wire: DistributedActorSystem, Sendable {\n"
        "  typealias ActorID = String\n"
        "  typealias InvocationEncoder = Call\n"
        "  typealias InvocationDecoder = Received\n"
        "  typealias ResultHandler = Answer\n"
        "  typealias SerializationRequirement = any Codable\n"
        "  func resolve<A: DistributedActor>(id: String, as type: A.Type) throws -> A? where A.ID == String { nil }\n"
        "  func assignID<A: DistributedActor>(_ type: A.Type) -> String where A.ID == String { \"own\" }\n"
        "  func actorReady<A: DistributedActor>(_ actor: A) where A.ID == String { print(\"ready\", actor.id) }\n"
        "  func resignID(_ id: String) {}\n"
        "  func makeInvocationEncoder() -> Call { Call() }\n"
        "  func remoteCall<A: DistributedActor, E: Error, R: Codable>(on actor: A, target: RemoteCallTarget, invocation: inout Call,\n"
        "      throwing: E.Type, returning: R.Type) async throws -> R where A.ID == String {\n"
        "    print(\"to\", actor.id, invocation.parts)\n"
        "    if let number = 7 as? R { return number }\n"
        "    if let text = \"text\" as? R { return text }\n"
        "    throw Lost()\n"
        "  }\n"
        "  func remoteCallVoid<A: DistributedActor, E: Error>(on actor: A, target: RemoteCallTarget, invocation: inout Call,\n"
        "      throwing: E.Type) async throws where A.ID == String {\n"
        "    print(\"to\", actor.id, invocation.parts)\n"
        "  }\n"
        "}\n"
        "@Resolvable\n"
        "protocol Greeter: DistributedActor where ActorSystem == Wire {\n"
        "  distributed func hi(_ name: String) -> String\n"
        "  distributed func add(a: Int, b: Int) async throws -> Int\n"
        "  distributed func tell(x: [Int])\n"
        "  distributed var count: Int { get }\n"
        "}\n"
        "@Resolvable\n"
        "protocol Twice: DistributedActor where ActorSystem: DistributedActorSystem<any Codable> {\n"
        "  distributed func twice<T: Codable & Sendable>(_ x: T) -> [T]\n"
        "  distributed func one() async -> Int\n"
        "}\n"
        "distributed actor Impl: Greeter {\n"
        "  typealias ActorSystem = Wire\n"
        "  var n = 0\n"
        "  distributed func hi(_ name: String) -> String { n += 1; return \"hi \\(name) \\(n)\" }\n"
        "  distributed func add(a: Int, b: Int) async throws -> Int { n += 1; return a + b }\n"
        "  distributed func tell(x: [Int]) { print(\"told\", x) }\n"
        "  distributed var count: Int { n }\n"
        "}\n"
        "func talk(_ g: some Greeter) async throws {\n"
        "  print(try await g.hi(\"you\"))\n"
        "  print(try await g.add(a: 1, b: 2))\n"
        "  try await g.tell(x: [1, 2])\n"
        "  print(try await g.count)\n"
        "}\n"
        "@main struct Main {\n"
        "  static func main() async throws {\n"
        "    let wire = Wire()\n"
        "    try await talk(Impl(actorSystem: wire))\n"
        "    try await talk(try $Greeter.resolve(id: \"far\", using: wire))\n"
        "    let other = try $Twice.resolve(id: \"away\", using: wire)\n"
        "    print(try await other.one())\n"
        "    do { print(try await other.twice(7)) } catch { print(\"failed:\", error) }\n"
        "  }\n"
        "}\n",
      .runs = true },
    { .name = "resolvable: not a protocol",
      .src =
        "import Distributed\n"
        "@Resolvable struct S {}\n",
      .refuse = "needs a protocol" },
    { .name = "resolvable: in a type",
      .src =
        "import Distributed\n"
        "enum Outer { @Resolvable protocol P: DistributedActor where ActorSystem == LocalTestingDistributedActorSystem { distributed func hi() } }\n",
      .refuse = "in another type" },
    { .name = "resolvable: backticks",
      .src =
        "import Distributed\n"
        "@Resolvable protocol `P`: DistributedActor where ActorSystem == LocalTestingDistributedActorSystem { distributed func hi() }\n",
      .refuse = "backticks" },
    { .name = "resolvable: modifier",
      .src =
        "import Distributed\n"
        "@Resolvable nonisolated protocol P: DistributedActor where ActorSystem == LocalTestingDistributedActorSystem { distributed func hi() }\n",
      .refuse = "with a modifier" },
    { .name = "resolvable: two requirements",
      .src =
        "import Distributed\n"
        "@Resolvable protocol P: DistributedActor where ActorSystem == LocalTestingDistributedActorSystem, ActorSystem: Sendable { distributed func hi() }\n",
      .refuse = "two requirements" },
    { .name = "resolvable: a list of bounds",
      .src =
        "import Distributed\n"
        "@Resolvable protocol P<T>: DistributedActor where ActorSystem == LocalTestingDistributedActorSystem { associatedtype T: Codable, Sendable }\n",
      .refuse = "list of protocols" },
    { .name = "resolvable: public requirement",
      .src =
        "import Distributed\n"
        "@Resolvable protocol P: DistributedActor where ActorSystem == LocalTestingDistributedActorSystem { public distributed func hi() }\n",
      .refuse = "access level" },
    { .name = "session entry: values and types",
      .src =
        "import FoundationModels\n"
        "struct Big: Sendable { var x = 1; static let zero = Big() }\n"
        "func make() -> Int { 3 }\n"
        "extension SessionPropertyValues {\n"
        "  @SessionPropertyEntry var a: Int = 1\n"
        "  @SessionPropertyEntry var b = \"x\"\n"
        "  @SessionPropertyEntry var c: [String] = []\n"
        "  @SessionPropertyEntry var d: String?\n"
        "  @SessionPropertyEntry var e: Int? = nil\n"
        "  @SessionPropertyEntry var f: Big = .zero\n"
        "  @SessionPropertyEntry var g = Big()\n"
        "  @SessionPropertyEntry var h: Big = Big(x: 2)\n"
        "  @SessionPropertyEntry var i: Int!\n"
        "  @SessionPropertyEntry var j: Int! = 1\n"
        "  @SessionPropertyEntry var k: @Sendable (Int) -> Int = { $0 + 1 }\n"
        "  @SessionPropertyEntry var l: (Int, String) = (1, \"a\")\n"
        "  @SessionPropertyEntry var m = 1.5\n"
        "  @SessionPropertyEntry var n = [1: \"a\"]\n"
        "  @SessionPropertyEntry var o = [1, 2] // trailing\n"
        "  /// doc\n"
        "  @SessionPropertyEntry var p: Int = make()\n"
        "  @SessionPropertyEntry var q: [String: Int]? = [:]\n"
        "  @SessionPropertyEntry var r: String = \"a\\(1)\"\n"
        "  @SessionPropertyEntry var s: Int = 1 + 2\n"
        "  @SessionPropertyEntry var t: Int = if true { 1 } else { 2 }\n"
        "  @SessionPropertyEntry var u: Big? = .zero\n"
        "  @SessionPropertyEntry() var v = -1\n"
        "  @SessionPropertyEntry var w: [Int]??\n"
        "  @SessionPropertyEntry var x = true\n"
        "  @SessionPropertyEntry var y: Set<Int> = [1]\n"
        "}\n"
        "func use(_ s: SessionPropertyValues) {\n"
        "  let _: String = s.b\n"
        "  let _: Big = s.g\n"
        "  let _: Double = s.m\n"
        "  let _: [Int: String] = s.n\n"
        "  let _: [Int] = s.o\n"
        "  let _: Int = s.v\n"
        "  let _: Bool = s.x\n"
        "  let _: Int = s.j\n"
        "  s.a += 1\n"
        "  s.o.append(3)\n"
        "  s.l.0 = 2\n"
        "}\n" },
    { .name = "session entry: modifiers and attributes",
      .src =
        "import FoundationModels\n"
        "extension SessionPropertyValues {\n"
        "  @SessionPropertyEntry public private(set) var a = 1\n"
        "  @SessionPropertyEntry internal var b: Int = 1\n"
        "  @SessionPropertyEntry fileprivate var c = 1.5\n"
        "  @SessionPropertyEntry private var d = [1: \"a\"]\n"
        "  @SessionPropertyEntry package var e: String = \"a\"\n"
        "  @SessionPropertyEntry final var f: String = \"a\"\n"
        "  @SessionPropertyEntry nonisolated var g: Bool = true\n"
        "  @SessionPropertyEntry public internal(set) var h: Int = 2\n"
        "  @FoundationModels.SessionPropertyEntry public var i: Int? = 2\n"
        "  @SessionPropertyEntry @available(*, deprecated) var j: Int = 2\n"
        "  @SessionPropertyEntry @MainActor var k: Int = 2\n"
        "  @SessionPropertyEntry @preconcurrency var l = 2\n"
        "#if DEBUG\n"
        "  @SessionPropertyEntry var x1: Int = 1\n"
        "#else\n"
        "  @SessionPropertyEntry var x2: Int = 1\n"
        "#endif\n"
        "}\n"
        "extension FoundationModels.SessionPropertyValues {\n"
        "  @SessionPropertyEntry var z: Int = 1\n"
        "}\n" },
    { .name = "session entry: a constant",
      .src =
        "import FoundationModels\n"
        "extension SessionPropertyValues { @SessionPropertyEntry let a: Int = 1 }\n",
      .refuse = "needs a 'var'" },
    { .name = "session entry: no value",
      .src =
        "import FoundationModels\n"
        "extension SessionPropertyValues { @SessionPropertyEntry var a: Int }\n",
      .refuse = "without a value" },
    { .name = "session entry: no value, Optional written out",
      .src =
        "import FoundationModels\n"
        "extension SessionPropertyValues { @SessionPropertyEntry var a: Optional<Int> }\n",
      .refuse = "without a value" },
    { .name = "session entry: computed",
      .src =
        "import FoundationModels\n"
        "extension SessionPropertyValues { @SessionPropertyEntry var a: Int { 1 } }\n",
      .refuse = "accessors or observers" },
    { .name = "session entry: observed",
      .src =
        "import FoundationModels\n"
        "extension SessionPropertyValues { @SessionPropertyEntry var a: Int = 1 { didSet {} } }\n",
      .refuse = "accessors or observers" },
    { .name = "session entry: two names",
      .src =
        "import FoundationModels\n"
        "extension SessionPropertyValues { @SessionPropertyEntry var a: Int = 1, b = 2 }\n",
      .refuse = "single name" },
    { .name = "session entry: a pattern",
      .src =
        "import FoundationModels\n"
        "extension SessionPropertyValues { @SessionPropertyEntry var (a, b) = (1, 2) }\n",
      .refuse = "single name" },
    { .name = "session entry: backticks",
      .src =
        "import FoundationModels\n"
        "extension SessionPropertyValues { @SessionPropertyEntry var `in`: Int = 1 }\n",
      .refuse = "single name" },
    { .name = "session entry: static",
      .src =
        "import FoundationModels\n"
        "extension SessionPropertyValues { @SessionPropertyEntry static var a: Int = 1 }\n",
      .refuse = "modifier" },
    { .name = "session entry: weak",
      .src =
        "import FoundationModels\n"
        "extension SessionPropertyValues { @SessionPropertyEntry weak var a: AnyObject? }\n",
      .refuse = "modifier" },
    { .name = "session entry: other attributes",
      .src =
        "import FoundationModels\n"
        "extension SessionPropertyValues { @SessionPropertyEntry @inlinable var a: Int = 1 }\n",
      .refuse = "together with" },
    { .name = "session entry: another type",
      .src =
        "import FoundationModels\n"
        "struct Z { @SessionPropertyEntry var a: Int = 1 }\n",
      .refuse = "outside of an extension" },
    { .name = "session entry: an alias of the type",
      .src =
        "import FoundationModels\n"
        "typealias V = SessionPropertyValues\n"
        "extension V { @SessionPropertyEntry var a: Int = 1 }\n",
      .refuse = "outside of an extension" },
    { .name = "session entry: at file scope",
      .src =
        "import FoundationModels\n"
        "@SessionPropertyEntry var a: Int = 1\n",
      .refuse = "outside of an extension" },
    { .name = "session entry: a type that is not known",
      .src =
        "import FoundationModels\n"
        "func make() -> Int { 1 }\n"
        "extension SessionPropertyValues { @SessionPropertyEntry var a = make() }\n",
      .refuse = "must be known" },
    { .name = "reportable: which properties count",
      .src =
        "import StateReporting\n"
        "import Foundation\n"
        "struct U {}\n"
        "@ReportableMetadata\n"
        "struct A {\n"
        "  private var a: Int = 1\n"
        "  fileprivate(set) var b: Bool = true\n"
        "  var c: [Int] = []\n"
        "  var d: [String: Int] = [:]\n"
        "  var e: (Int, Int) = (1, 2)\n"
        "  var f: U = U()\n"
        "  var g: Foundation.Date = Date(timeIntervalSince1970: 0)\n"
        "  var h: Swift.Int = 1\n"
        "  var i: Int { get { 1 } }\n"
        "  var i2: Int { get { 1 } set {} }\n"
        "  var j: String?, k: Int = 1\n"
        "  var l: Array<Int> = []\n"
        "  var o: Int! = 1\n"
        "  var q: CGFloat = 1, r: Float = 1\n"
        "  @ReportableMetadataKey(\"s\\\"x\") var s: UInt8 = 1\n"
        "  @ReportableMetadataKey(\"t1\") var t: Int? = 1\n"
        "  @ReportableMetadataKey(\"\") var v: Int = 1\n"
        "  @ReportableMetadataKey(\"v2\") var v2 = 1\n"
        "  @ReportableMetadataKey(\"\\u{41}\") var w: Int = 1\n"
        "  @ReportableMetadataKey(\"z1\") @ReportableMetadataIgnored var z: Int = 1\n"
        "  @ReportableMetadataIgnored @ReportableMetadataKey(\"z1\") var z1: Int = 1\n"
        "  @StateReporting.ReportableMetadataIgnored var q2: Int = 1\n"
        "  @StateReporting::ReportableMetadataIgnored var q7: Int = 1\n"
        "  @StateReporting::ReportableMetadataKey(\"q9\") var q8: Int = 1\n"
        "  @StateReporting.ReportableMetadataKey(\"q11\") var q10: Int = 1\n"
        "  @available(macOS 27, *) var q3: Int { 1 }\n"
        "  let q4: Int = 1, q5: Int = 1\n"
        "  @available(*, deprecated) let q6: Int = 1\n"
        "  var `r1`: Int = 1\n"
        "  var `class`: Int = 1\n"
        "  var r2: Optional<Int> = 1\n"
        "  var r4: Int?? = 1\n"
        "  var _u: Int { 1 }\n"
        "  var x0 = 3, x1: Int = 1\n"
        "  let z5: (Int) = 1\n"
        "  let (z6): Int = 1\n"
        "  var (y0, y1): (Int, Int) = (1, 1)\n"
        "  var y2: Int = 1 { didSet {} }\n"
        "  static let y3 = { 1 }()\n"
        "  func foo() -> Int {\n"
        "#if DEBUG\n"
        "    1\n"
        "#else\n"
        "    2\n"
        "#endif\n"
        "  }\n"
        "}\n"
        "extension ReportableMetadata {\n"
        "  func show() { print(metadataDictionary.keys.sorted(), metadataDictionary.count) }\n"
        "}\n"
        "@main struct Main {\n"
        "  static func main() {\n"
        "    let a = A()\n"
        "    a.show()\n"
        "    for (k, v) in a.metadataDictionary.sorted(by: { $0.key < $1.key }) { print(k, v) }\n"
        "  }\n"
        "}\n",
      .runs = true },
    { .name = "reportable: every type",
      .src =
        "import StateReporting\n"
        "import Foundation\n"
        "@ReportableMetadata\n"
        "struct A {\n"
        "  var v1: Int { fatalError() }\n"
        "  var v2: Int8 { fatalError() }\n"
        "  var v3: Int16 { fatalError() }\n"
        "  var v4: Int32 { fatalError() }\n"
        "  var v5: Int64 { fatalError() }\n"
        "  var v6: Int128 { fatalError() }\n"
        "  var v7: UInt { fatalError() }\n"
        "  var v8: UInt8 { fatalError() }\n"
        "  var v9: UInt16 { fatalError() }\n"
        "  var v10: UInt32 { fatalError() }\n"
        "  var v11: UInt64 { fatalError() }\n"
        "  var v12: UInt128 { fatalError() }\n"
        "  var v13: Float { fatalError() }\n"
        "  var v14: Double { fatalError() }\n"
        "  var v15: Float16 { fatalError() }\n"
        "  var v16: Float32 { fatalError() }\n"
        "  var v17: Float64 { fatalError() }\n"
        "  var v19: CGFloat { fatalError() }\n"
        "  var v20: Bool { fatalError() }\n"
        "  var v21: String { fatalError() }\n"
        "  var v22: Substring { fatalError() }\n"
        "  var v23: Character { fatalError() }\n"
        "  var v24: Date { fatalError() }\n"
        "  var v25: Data { fatalError() }\n"
        "  var v26: URL { fatalError() }\n"
        "  var v27: UUID { fatalError() }\n"
        "  var v28: Decimal { fatalError() }\n"
        "  var v29: TimeInterval { fatalError() }\n"
        "  var v30: NSNumber { fatalError() }\n"
        "  var v33: ReportableMetadataValue { fatalError() }\n"
        "  var v34: Any { fatalError() }\n"
        "  var v36: CFTimeInterval { fatalError() }\n"
        "  var v37: Duration { fatalError() }\n"
        "  var v39: Never { fatalError() }\n"
        "  var v40: Void { fatalError() }\n"
        "  var v45: any Error { fatalError() }\n"
        "  var v46: Self { fatalError() }\n"
        "}\n" },
    { .name = "reportable: kinds of types",
      .src =
        "import StateReporting\n"
        "import Foundation\n"
        "@ReportableMetadata struct C {}\n"
        "@ReportableMetadata final class D { var a: Int = 1; weak var w: D?; lazy var p: Int = 1 }\n"
        "@ReportableMetadata public struct E: Sendable, Codable { let a: Int }\n"
        "@ReportableMetadata package struct G<T: Hashable> where T: Codable { var a: Int = 1 }\n"
        "@StateReporting.ReportableMetadata class K: NSObject { let a: Int = 1 }\n"
        "struct Out {\n"
        "  @ReportableMetadata fileprivate struct In { var a: Int = 1; struct More { var b: Int = 1 } }\n"
        "}\n"
        "extension Out { @ReportableMetadata public final class Q { let a: Int = 1 } }\n" },
    { .name = "reportable: availability of the type and around it",
      .src =
        "import StateReporting\n"
        "@available(macOS 27.0, *) @ReportableMetadata struct A { let a: Int }\n"
        "@available(macOS 27.0, *) struct O { @ReportableMetadata struct P { let a: Int } }\n",
      .target = "arm64-apple-macos14.0" },
    { .name = "reportable: availability twice",
      .src =
        "import StateReporting\n"
        "@available(macOS 27.0, *) struct O { @available(macOS 27.1, *) @ReportableMetadata struct P { let a: Int } }\n",
      .refuse = "both on the type and around it" },
    { .name = "reportable: an enum",
      .src =
        "import StateReporting\n"
        "@ReportableMetadata enum E: String { case a, b }\n",
      .refuse = "needs a struct or class" },
    { .name = "reportable: an actor",
      .src =
        "import StateReporting\n"
        "@ReportableMetadata actor E { var a: Int = 1 }\n",
      .refuse = "needs a struct or class" },
    { .name = "reportable: conforms already",
      .src =
        "import StateReporting\n"
        "@ReportableMetadata struct E: ReportableMetadata { var a: Int = 1 }\n",
      .refuse = "conforms already" },
    { .name = "reportable: its own dictionary",
      .src =
        "import StateReporting\n"
        "@ReportableMetadata struct E { var a: Int = 1; var metadataDictionary: Int { 1 } }\n",
      .refuse = "its own 'metadataDictionary'" },
    { .name = "reportable: conditional members",
      .src =
        "import StateReporting\n"
        "@ReportableMetadata struct E {\n"
        "#if DEBUG\n"
        "  var a: Int = 1\n"
        "#else\n"
        "  var b: Int = 1\n"
        "#endif\n"
        "}\n",
      .refuse = "'#if' in a type" },
    { .name = "reportable: a local type",
      .src =
        "import StateReporting\n"
        "func f() { @ReportableMetadata struct L { let a: Int }; _ = L(a: 1) }\n",
      .refuse = "local type" },
    { .name = "reportable: a static property",
      .src =
        "import StateReporting\n"
        "@ReportableMetadata struct L { static let a: Int = 1 }\n",
      .refuse = "static property" },
    { .name = "reportable: a key in several lines",
      .src =
        "import StateReporting\n"
        "@ReportableMetadata struct L { @ReportableMetadataKey(\"\"\"\n"
        "  abc\n"
        "  \"\"\") var a: Int }\n",
      .refuse = "literal in one line" },
    { .name = "reportable: a raw key",
      .src =
        "import StateReporting\n"
        "@ReportableMetadata struct L { @ReportableMetadataKey(#\"r\\a\"#) var a: Int }\n",
      .refuse = "literal in one line" },
    { .name = "reportable: a key that is computed",
      .src =
        "import StateReporting\n"
        "@ReportableMetadata struct L { @ReportableMetadataKey(\"a\\(1)\") var a: Int }\n",
      .refuse = "literal in one line" },
    { .name = "reportable: a key in parens",
      .src =
        "import StateReporting\n"
        "@ReportableMetadata struct L { @ReportableMetadataKey((\"k\")) var a: Int }\n",
      .refuse = "literal in one line" },
    { .name = "a macro that only '@Model' writes",
      .src =
        "struct L { @_PersistedProperty var a: Int }\n",
      .refuse = "a part of '@Model'", .impl = "SwiftDataMacros.PersistedPropertyMacro" },
    { .name = "a macro that only '@State' writes",
      .src =
        "struct L { @_StateProjectedValue var a: Int }\n",
      .refuse = "a part of '@State'", .impl = "SwiftUIMacros.StateProjectedValueMacro" },
    { .name = "a macro that only the importer writes",
      .src =
        "@_SwiftifyImport(.countedBy(pointer: .param(1), count: \"n\")) func f(_ p: UnsafePointer<Int32>, _ n: Int32) {}\n",
      .refuse = "importer of C headers", .impl = "SwiftMacros.SwiftifyImportMacro" },
};

static int g_mode = 6;

/* ---- The pass ---- */

static const char *g_impl;

static DsMacroAnswer known_impl(void *ctx, const DsMacroUse *use, DsMacroImpls *out) {
    (void)ctx;
    (void)use;
    *out = (DsMacroImpls){ &g_impl, 1, NULL };
    return DS_MACRO_KNOWN;
}

static bool expand(DsCtx *c, SourceFile *sf, const char *src) {
    MacroConfig cfg;
    MacroExpandResult r;
    macro_config_init_defaults(&cfg);
    cfg.module_name = "Program";
    cfg.swift_major = g_mode;
    macro_expand_file(c->arena, sf, &cfg, &r);
    c->swift_major = g_mode;
    c->source = sv_from_cstr(src);
    return ds_test_macros(c, sf);
}

/* ---- Expansions as a list of texts ----
 *
 * The reference compiler writes the initial value of a key into its declaration, and accessors that return it into an
 * expansion of its own. Both sides are taken apart here: the key with the type alone, and accessors as those of `x`. */

typedef struct Found {
    DsCtx *c;
    DsVec texts, untyped;   /* AstDecl of keys whose type only the initial value tells */
    const struct Found *other;
    const char *why;
} Found;

/* `$` before a letter is spelled `dlr_`: a source may not declare such a name. */
static char *without_dollars(Arena *a, const char *text, size_t len) {
    char *out = (char *)arena_alloc(a, len * 4 + 1, 1);
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        const char next = i + 1 < len ? (char)(text[i + 1] | 0x20) : ' ';
        if (text[i] == '$' && next >= 'a' && next <= 'z') {
            memcpy(out + n, "dlr_", 4);
            n += 4;
        } else {
            out[n++] = text[i];
        }
    }
    out[n] = '\0';
    return out;
}

static void add_decl(Found *f, const AstDecl *d) {
    const DsPrintOptions o = { .keep_dollar = true };
    const char *text = ds_print_decl(f->c->arena, d, &o, &f->why);
    if (text) ds_push(f->c, &f->texts, without_dollars(f->c->arena, text, strlen(text)));
}

static AstDecl *parse_piece(Found *f, const char *text) {
    SourceFile *sf = ds_parse_or_report(f->c->arena, text, "an expansion of the reference compiler");
    if (!sf || sf->decl_count == 0) {
        f->why = "an expansion that is not a declaration";
        printf("  it is: %.600s\n", text);
        return NULL;
    }
    /* it may repeat a `#if` of the program, which our pass never sees */
    MacroConfig cfg;
    MacroExpandResult r;
    macro_config_init_defaults(&cfg);
    macro_expand_file(f->c->arena, sf, &cfg, &r);
    for (uint32_t i = 1; i < sf->decl_count; i++) add_decl(f, sf->decls[i]);
    return sf->decls[0];
}

static void add_accessors(Found *f, const AstPatternBinding *b) {
    AstDecl *d = parse_piece(f, "var x: Int { get { 0 } }");
    AstPatternBinding *x = &d->as.var_decl.bindings[0];
    x->accessors = b->accessors;
    x->accessor_count = b->accessor_count;
    add_decl(f, d);
}

static bool is_key(const AstDecl *d) {
    return d->kind == DECL_STRUCT && sv_starts_with_cstr(d->as.type_decl.name.name, "__Key_");
}

static bool is_untyped(const Found *f, StrView name) {
    for (uint32_t i = 0; i < f->untyped.count; i++) {
        if (sv_eq(((const AstDecl *)f->untyped.items[i])->as.type_decl.name.name, name)) return true;
    }
    return false;
}

static void add_key(Found *f, const AstDecl *key, bool ours) {
    AstDecl *d = ds_clone_decl(f->c, key);
    AstDecl *value = d->as.type_decl.members[0];
    AstPatternBinding *b = &value->as.var_decl.bindings[0];
    if (ours) add_accessors(f, b);
    if (!ours && !b->type) ds_push(f->c, &f->untyped, d);
    if (is_untyped(ours ? f->other : f, d->as.type_decl.name.name)) b->type = NULL;
    if (!b->type) b->type = ds_named_type(f->c, sv_from_cstr("Inferred"), NULL, 0, d->loc);
    value->attrs.count = 0;
    b->init = NULL;
    b->accessors = NULL;
    b->accessor_count = 0;
    b->has_accessor_block = false;
    add_decl(f, d);
}

static bool mentions_type(const AstDecl *d, const char *name) {
    const AstWhereClause *w = &d->as.type_decl.where_clause;
    for (uint32_t i = 0; i < w->req_count; i++) {
        if (w->reqs[i].rhs->kind == TYPE_NAMED && sv_eq_cstr(w->reqs[i].rhs->as.named.name.name, name)) return true;
    }
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++) {
        const AstType *t = d->as.type_decl.inherits[i];
        if (t->kind == TYPE_NAMED && sv_eq_cstr(t->as.named.name.name, name)) return true;
    }
    return false;
}

/* What the pass has written. The programs themselves have no `_modify` and none of these names. */
static DsWalk find_ours(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    Found *f = (Found *)ctx;
    AstDecl *d = *slot;
    if (is_key(d)) {
        add_key(f, d, true);
        return DS_SKIP;
    }
    if (d->kind == DECL_ACTOR && d->as.type_decl.name.name.ptr[0] == '$') add_decl(f, d);
    if (d->kind == DECL_EXTENSION && mentions_type(d, "_DistributedActorStub")) add_decl(f, d);
    if (d->kind == DECL_EXTENSION && mentions_type(d, "ReportableMetadata")) {
        AstDecl *copy = ds_clone_decl(f->c, d);
        copy->attrs.count = 0; /* implied by those of the type */
        add_decl(f, copy);
    }
    if (d->kind != DECL_VAR || d->as.var_decl.bindings[0].pattern->kind != PAT_IDENT) return DS_GO;
    const AstPatternBinding *b = &d->as.var_decl.bindings[0];
    if (sv_eq_cstr(b->pattern->as.ident.name, "metadataDictionary")) add_decl(f, d);
    if (b->accessor_count == 3 && sv_eq_cstr(b->accessors[2].kind, "_modify")) add_accessors(f, b);
    return DS_GO;
}

/* The expansions in a dump: `@__swiftmacro_...`, a line, the text, a line. */
static bool read_dump(Found *f, const char *dump) {
    static const char k_line[] = "------------------------------\n";
    for (const char *p = dump; (p = strstr(p, "@__swiftmacro_")) != NULL;) {
        const char *text = strstr(p, k_line);
        const char *end = text ? strstr(text + sizeof(k_line) - 1, k_line) : NULL;
        if (!end) return true;
        text += sizeof(k_line) - 1;
        p = end;
        while (text < end && strchr(" \t\n", *text)) text++;
        if (text == end) continue;
        const size_t len = (size_t)(end - text);
        const bool accessors = *text == '{';
        char *piece = (char *)arena_alloc(f->c->arena, len + 16, 1);
        snprintf(piece, len + 16, "%s%.*s", accessors ? "var x: Int " : "", (int)len, text);
        /* `yield &x` and `yield(&x)` are the same tree, printed by where the operand is */
        char *yield = accessors ? strstr(piece, "yield &") : NULL;
        if (yield) {
            yield[5] = '(';
            *strchr(yield, '\n') = ')';
        }
        const AstDecl *d = parse_piece(f, without_dollars(f->c->arena, piece, strlen(piece)));
        if (!d) return false;
        if (is_key(d)) add_key(f, d, false);
        else if (accessors) add_accessors(f, &d->as.var_decl.bindings[0]);
        else add_decl(f, d);
    }
    return true;
}

static char *dump_of(Arena *a, const char *dir, const char *src, const char *target) {
    char file[96], out[96], err[96];
    snprintf(file, sizeof(file), "%s/te.swift", dir);
    snprintf(out, sizeof(out), "%s/out", dir);
    snprintf(err, sizeof(err), "%s/err", dir);
    ds_write_all(file, src, strlen(src));
    const char *argv[] = { "swiftc", "-swift-version", g_mode == 5 ? "5" : "6", "-parse-as-library", "-suppress-warnings",
                           "-package-name", "pack", "-target", target, "-typecheck", file, "-Xfrontend",
                           "-dump-macro-expansions", NULL };
    const int status = ds_run_program(argv, out, err, 90);
    DsText o = ds_read_all(out), e = ds_read_all(err);
    char *all = (char *)arena_alloc(a, o.len + e.len + 1, 1);
    memcpy(all, o.ptr, o.len);
    memcpy(all + o.len, e.ptr, e.len + 1);
    free(o.ptr);
    free(e.ptr);
    if (status == 0) return all;
    const char *error = strstr(all, "error:");
    while (error && error > all && error[-1] != '\n') error--;
    ds_fail("the reference compiler reports an error:", error ? error : all, 12);
    return NULL;
}

static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static bool compare(Found *ours, Found *theirs) {
    static const char *const k_sides[] = { "ours", "the reference compiler's" };
    uint32_t i = 0, j = 0, wrong = 0;
    if (ours->texts.count) qsort(ours->texts.items, ours->texts.count, sizeof(void *), by_text);
    if (theirs->texts.count) qsort(theirs->texts.items, theirs->texts.count, sizeof(void *), by_text);
    while (i < ours->texts.count || j < theirs->texts.count) {
        const char *a = i < ours->texts.count ? (const char *)ours->texts.items[i] : NULL;
        const char *b = j < theirs->texts.count ? (const char *)theirs->texts.items[j] : NULL;
        const int order = !a ? 1 : !b ? -1 : strcmp(a, b);
        if (order != 0 && wrong++ < 8) printf("  only in %s: %.900s\n", k_sides[order > 0], order < 0 ? a : b);
        i += order <= 0;
        j += order >= 0;
    }
    return wrong == 0;
}

static bool check_refusal(const Case *t, const DsCtx *c) {
    bool found = false;
    for (uint32_t i = 0; i < c->refusal_count; i++) found |= strstr(c->refusals[i].why, t->refuse) != NULL;
    for (uint32_t i = 0; !found && i < c->refusal_count; i++) {
        printf("  refused for another reason: %s\n", c->refusals[i].why);
    }
    if (c->refusal_count == 0) printf("  nothing was refused\n");
    return found;
}

static bool check_expansion(const Case *t, DsCtx *c, SourceFile *sf, const char *dir) {
    const char *target = t->target ? t->target : "arm64-apple-macos27.0", *why = NULL;
    const char *text = ds_print_file(c->arena, sf, NULL, &why);
    if (!text) return ds_fail("cannot be printed:", why, 2);
    Found theirs = { .c = c }, ours = { .c = c, .other = &theirs };
    const char *dump = dump_of(c->arena, dir, t->src, target);
    if (!dump || !read_dump(&theirs, dump)) return false;
    ds_walk_file(&(DsVisitor){ .ctx = &ours, .decl = find_ours }, sf);
    if (ours.why || theirs.why) return ds_fail("cannot be printed:", ours.why ? ours.why : theirs.why, 2);
    if (theirs.texts.count == 0) return ds_fail("the reference compiler expanded nothing", "", 0);
    bool ok = compare(&ours, &theirs);
    const char *flags[4] = { "-target", target, "-package-name", "pack" };
    const DsBuild after = { text, g_mode, false, flags }, before = { t->src, g_mode, false, flags };
    const DsOutcome y = ds_build_and_run(dir, &after, !t->runs);
    if (!y.built) ok = ds_fail("the program does not compile after the pass:", y.output.ptr, 24);
    if (ok && t->runs) {
        const DsOutcome x = ds_build_and_run(dir, &before, false);
        if (!x.built || x.status != 0 || x.output.len == 0) return ds_fail("the program does not run:", x.output.ptr, 12);
        ok = x.status == y.status && strcmp(x.output.ptr, y.output.ptr) == 0;
        if (!ok) ds_print_difference(x.output.ptr, y.output.ptr);
    }
    if (!ok) ds_print_lines(text, 120);
    printf("%s %s (mode %d): %u expansions\n", ok ? "ok  " : "FAIL", t->name, g_mode, theirs.texts.count);
    return ok;
}

static bool run_case(const Case *t) {
    Arena arena;
    arena_init(&arena, 1 << 20);
    char dir[] = "/tmp/ds_more.XXXXXX";
    if (!mkdtemp(dir)) return false;
    SourceFile *sf = ds_parse_or_report(&arena, t->src, "the program");
    bool ok = sf != NULL;
    if (ok) {
        DsCtx c;
        DsFacts facts = *ds_facts_from_files(&arena, &sf, 1);
        g_impl = t->impl;
        if (g_impl) facts.macro_impl = known_impl;
        ds_init(&c, &arena, &facts);
        const bool done = expand(&c, sf, t->src);
        if (t->refuse) {
            ok = check_refusal(t, &c) && !done;
        } else {
            for (uint32_t i = 0; i < c.refusal_count; i++) {
                printf("  refused in line %u: %s\n", c.refusals[i].loc.line, c.refusals[i].why);
            }
            ok = check_expansion(t, &c, sf, dir) && done;
        }
    }
    if (t->refuse || !ok) printf("%s %s (mode %d)\n", ok ? "ok  " : "FAIL", t->name, g_mode);
    const char *rm[] = { "rm", "-rf", dir, NULL };
    (void)ds_run_program(rm, "/dev/null", "/dev/null", 20);
    arena_free(&arena);
    return ok;
}

/* Every case runs in its own process, a few at a time, in both modes, and prints its report at once at the end. */
int main(int argc, char **argv) {
    uint32_t failed = 0, runs = 0, running = 0;
    for (uint32_t i = 0; i < 2 * DS_COUNT(k_cases) || running > 0;) {
        if (i < 2 * DS_COUNT(k_cases) && running < DS_PARALLEL) {
            const Case *t = &k_cases[i / 2];
            g_mode = i++ % 2 ? 5 : 6;
            if (argc > 1 && !strstr(t->name, argv[1])) continue;
            fflush(NULL);
            const pid_t pid = fork();
            if (pid == 0) {
                static char buffer[1 << 20];
                setvbuf(stdout, buffer, _IOFBF, sizeof(buffer));
                const bool ok = run_case(t);
                fflush(NULL);
                _exit(ok ? 0 : 1);
            }
            if (pid < 0) return 1;
            runs++;
            running++;
            continue;
        }
        int status = 0;
        if (wait(&status) < 0) break;
        running--;
        if (WIFSIGNALED(status)) printf("FAIL a case was killed by signal %d\n", WTERMSIG(status));
        failed += status != 0;
    }
    printf("SUMMARY more: %u runs, %u passed, %u failed\n", runs, runs - failed, failed);
    return failed > 0 || runs == 0;
}
