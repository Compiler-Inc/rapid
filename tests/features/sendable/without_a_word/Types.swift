// Which types can be sent though nothing says so.
class Plain { var n = 1 }
@globalActor actor Own { static let shared = Own() }
@MainActor protocol OnMain {}
protocol Refined: OnMain {}
protocol Free {}

func kind<T>(_ t: T.Type) -> String { "any" }
func kind<T: Sendable>(_ t: T.Type) -> String { "sendable" }

// Only its actor can use what is inside.
@MainActor struct MainStruct { var a = Plain() }
@MainActor enum MainEnum { case a(Plain) }
@Own struct OwnStruct<T> { var t: T }
@MainActor public struct OpenStruct { var a = Plain() }
struct ByProtocol: OnMain { var a = Plain() }
struct ByRefined: Refined { var a = Plain() }
final class ClassByProtocol: Free, OnMain { var n = 1 }
struct ByExtension { var a: Plain }
extension ByExtension: OnMain {}
@MainActor class Root {}
class Below: Root {}
@MainActor class OverPlain: Plain {}
struct Holds { var a: MainStruct; var b: ClassByProtocol }

// Fields for which the author vouches.
struct Vouched { nonisolated(unsafe) var a = Plain() }
struct VouchedOnce { nonisolated(unsafe) var a = Plain(); var b = Plain() }

// Taken back.
struct Never: ~Sendable { var n = 1 }
enum NeverEnum: ~Sendable { case a }
@MainActor struct NeverMain: ~Sendable { var n = 1 }
struct HoldsNever { var a: Never }

// Types with a function inside.
typealias OnOwn = @Own () -> Void
struct Handlers { var a: @Own () -> Void; var b: @convention(c) (Int) -> Int }
struct Handler { var a: () -> Void }

// Users of a public type rely on what it says.
public enum Space {}
public extension Space { struct Inner { var n = 1 }; internal struct Kept { var n = 1 }; enum Deep { struct In { var n = 1 } } }
extension Space { public struct Said { var n = 1 }; struct Unsaid { var n = 1 } }
public extension Int { struct Nested { var n = 1 } }
struct UsesInner { var a: Space.Inner }

// One that stores itself cannot be sent, one that holds itself in a collection can.
enum Expression { case number(Int); indirect case sum(Expression, Expression) }
indirect enum Chain<T> { case end; case link(T, Chain<T>) }
enum Left { case end; indirect case right(Right) }
enum Right { indirect case left(Left) }
struct Tree { var n: Int; var kids: [Tree] }
struct UsesExpression { var e: Expression }

struct Picks<T> { var t: T }
extension Picks { func pick() -> String { "any" } }
extension Picks where T: Sendable { func pick() -> String { "sendable" } }
