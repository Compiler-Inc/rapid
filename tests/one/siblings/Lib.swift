import Observation
public struct Row: Equatable { public var id: Int; public var name: String; public init(id: Int, name: String) { self.id = id; self.name = name } }
public struct Key: Hashable, Sendable { public let a: Int; public let b: String?; public init(a: Int, b: String?) { self.a = a; self.b = b } }
public struct Box<T> { public var value: T; public init(_ v: T) { value = v } }
extension Box: Equatable where T: Equatable {}
public enum Kind: String, Sendable { case a, b; public static var all: [Kind] { [.a, .b] } }
public enum Plain { case one, two }
public enum Load { case none, some(Int), text(String, count: Int) }
public enum Rank: Int, Comparable { case low = 1, high = 5; public static func < (a: Rank, b: Rank) -> Bool { a.rawValue < b.rawValue } }
open class Shape { public var side = 3; public init() {}; open func area() -> Int { side * side }; public func fixed() -> Int { side } }
open class Tagged: Shape { public let tag: String; public init(tag: String) { self.tag = tag; super.init() }; open override func area() -> Int { 1 }; open var label: String { tag } }
public protocol Named { var title: String { get }; associatedtype Part; func part() -> Part }
public extension Named { var twice: String { title + title } }
public protocol Watcher: AnyObject { func saw(_ n: Int); var count: Int { get set } }
public extension Watcher { func seen(_ n: Int) { saw(n + 1) } }
public let limit = 10
public nonisolated(unsafe) var counter = 0
public func add(_ a: Int, _ b: Int = 5) -> Int { a + b }
public func each<T>(_ xs: [T], _ f: (T) throws -> Void) rethrows { for x in xs { try f(x) } }
public func later(_ n: Int) async -> Int { n * 2 }
public final class Store: @unchecked Sendable { public static let shared = Store(); public init() {}; public private(set) var rows: [Row] = []; public func put(_ r: Row) { rows.append(r) }; public subscript(i: Int) -> Row { rows[i] } }
public struct Failure: Error { public let code: Int; public init(code: Int) { self.code = code } }
public enum Trouble: Error { case empty, code(Int) }
public actor Bank { public init() {}; public var sum = 0; public func pay(_ n: Int) -> Int { sum += n; return sum } }
extension Int { public var tripled: Int { self * 3 } }
extension Array where Element == Int { public func total() -> Int { reduce(0, +) } }
public struct Options: OptionSet, Sendable { public let rawValue: Int; public init(rawValue: Int) { self.rawValue = rawValue }; public static let x = Options(rawValue: 1); public static let y = Options(rawValue: 2) }
public struct Outer { public struct Inner { public var n = 4; public init() {} }; public var inner = Inner(); public init() {} }
public typealias Handler = (Int) -> String
public struct Wrap: CustomStringConvertible { public let n: Int; public init(_ n: Int) { self.n = n }; public var description: String { "wrap \(n)" } }
public struct Person: Codable, Identifiable { public var id: Int; public var name: String; public init(id: Int, name: String) { self.id = id; self.name = name } }
open class Holder<T> { public var item: T; private var hits = 0; public init(_ t: T) { item = t }; open func get() -> T { hits += 1; return item } }
public func greet(name: String = ["a", "b"].map { $0 + "!" }.joined(), times: Int = limit) -> String { name + String(times) }
@usableFromInline struct Hidden { @usableFromInline var a = 1; @usableFromInline init() {} }
public func shown(_ n: Int = Hidden().a + limit, by f: (Int) -> Int = { $0 * 2 }) -> Int { f(n) }
public struct Theme: Sendable { public static let plain = Theme(size: 4); public var size: Int; public init(size: Int = 2 * limit) { self.size = size } }
public func paint(_ t: Theme = .plain, note: @autoclosure () -> String = "n\(limit)", list: [Theme] = [.plain, Theme()]) -> String { "\(t.size) \(note()) \(list.count)" }
@usableFromInline func inner(_ n: Int) -> Int { n + 100 }
public struct Free: Sendable { public var n = 3; public init() {}
    @_alwaysEmitIntoClient public func more(_ k: Int = 1) -> Int { let all = [k, 2]; return inner(n) + all.reduce(0) { $0 + $1 } }
    @_alwaysEmitIntoClient public var double: Int { n * 2 }
    @_alwaysEmitIntoClient public static func make() -> Free { var f = Free(); f.n = 8; return f }
    @_alwaysEmitIntoClient public init(twice k: Int) { self.init(); n = k * 2 } }
@_alwaysEmitIntoClient public func summed<T>(_ xs: [T], by f: (T) -> Int) -> Int { var s = 0; for x in xs { s += f(x) }; return s }
@inlinable public func halved(_ n: Int) -> Int { n / 2 }
extension Named { @_alwaysEmitIntoClient public func said(_ n: Int) -> String { (0..<n).map { "\($0)" + title }.joined(separator: ",") } }
open class Speaker<T: Equatable & Sendable> { public init() {}
    public func now(_ work: @escaping @MainActor () -> Void, orFail: (@MainActor (Int) -> Void)? = nil) { let f = work; Swift.print(type(of: f)) }
    open func show(_ t: T, on place: @MainActor (T) -> Int) -> T { t } }
package struct Setup { package var n: Int; package var word: String; package init(n: Int = limit * 2, word: String = "w") { self.n = n; self.word = word }
    package func grow(by k: Int = 3) -> Setup { Setup(n: n + k) } }
package class Inner { package init(_ n: Int = 6) { self.n = n }; package var n: Int; package func more(_ k: Int = 1) -> Int { n + k } }
public func onMain(_ work: @escaping @MainActor () -> Void) -> @MainActor () -> Void { work }
open class Presenter {
    public private(set) var works: [@MainActor () async throws -> Void] = []
    public init() {}
    public func run(_ work: @escaping @MainActor () async throws -> Void) { works.append(work) }
    public func run(_ work: @escaping @MainActor () async throws -> Void, orFail handle: @escaping @MainActor (any Error) -> Void) -> @MainActor (any Error) -> Void { works.append(work); return handle }
    public func bind<O: AnyObject>(toMain method: @escaping (O) -> @MainActor (Int) -> Void, whileExists o: O) -> @MainActor (Int) -> Void { method(o) }
    open var done: (@MainActor (Int) -> Void)?
}
public struct Steps { public var step: @MainActor (Int) -> String; public init(step: @escaping @MainActor (Int) -> String) { self.step = step } }
public typealias Step = @MainActor (Int) -> String
public func plain(_ step: @escaping Step, _ other: @escaping (Int) async -> Int) -> Step { step }
@_spi(Tools) extension Person { public static func dynamic(_ n: Int) -> String { "lib \(n)" }; public var badge: String { "lib badge" } }
extension Person { @_spi(Tools) public func label() -> String { "lib label" }; @_spi(Other) public func other() -> String { "lib other" } }
@_spi(Tools) public func toolName() -> String { "lib tool" }
@_spi(Tools) public struct Gauge { public let n: Int; public init(_ n: Int) { self.n = n } }
public struct Scanner { public let text: String; public init(text: String, at start: Int) { self.text = "\(text) \(start)" } }
public struct Tapped: Sendable { let handler: @Sendable (Int) -> String; public init(_ handler: @escaping @Sendable (Int) -> String) { self.handler = handler }; public func callAsFunction(_ n: Int) -> String { handler(n) } }
@Observable public final class Counts { public init() {}; public var tapped = Tapped { "tapped \($0)" }; public var words = ["a", "b"].map { $0 + "!" } }
public final class Late { public init() {}; public lazy var rows = [Row(id: 1, name: "one")].map(\.name); public lazy var tapped = Tapped { String($0 * 2) }; public var seen: Set = [7]; public private(set) lazy var last: Dictionary = ["k": 5] }
struct Opened { let title: String; var seen: Set = [1, 2] }
public func opened(_ n: Int = [4, 2].count) -> Int { n + Opened(title: "a").seen.count * 10 + Opened(title: "b", seen: [n]).seen.count }
@propertyWrapper public struct Even<T: BinaryInteger> {
    public var wrappedValue: T
    public init(wrappedValue: T) { self.wrappedValue = wrappedValue / 2 * 2 }
}
struct Pair { @Even var left = 5; let name: String }
public func pair(_ name: String = "ab") -> String { let p = Pair(name: name); return "\(p.left) \(p.name)" }
@MainActor @preconcurrency public protocol Aged { var name: String { get } }
@MainActor public protocol Young {}
extension Aged {
    public func after(_ go: @escaping @Sendable (Int) -> Void) -> String { go(1); return name }
    public func here(_ go: @escaping @MainActor () -> Void) { go() }
    @MainActor public func told(_ go: @escaping @Sendable (Int) -> Void) { go(2) }
    public func both<T: Sendable>(_ t: T, _ s: any Sendable) { print(t, s) }
    public var step: @Sendable (Int) -> Int { { $0 + 1 } }
}
extension Young { public func fresh(_ go: @escaping @Sendable (Int) -> Void) { go(3) } }
public struct Elder: Aged {
    public var name: String, last: (@Sendable (Int) -> Void)?
    public init(_ name: String, _ go: @escaping @Sendable (Int) -> Void) { self.name = name; last = go }
    public subscript(_ go: @Sendable (Int) -> Int) -> Int { go(4) }
    public struct Inner { public init() {}; public func within(_ go: @Sendable (Int) -> Void) { go(5) } }
}
public struct First: Aged, Young { public init() {}; public let name = "first"; public func turn(_ go: @Sendable (Int) -> Void) { go(6) } }
public struct Second: Young, Aged { public init() {}; public let name = "second"; public func turn(_ go: @Sendable (Int) -> Void) { go(7) } }
open class Senior: Aged { public init() {}; public let name = "senior"; public final var then: (@Sendable (Int) -> Void)?; open func run(_ go: @Sendable (Int) -> Void) { go(9) } }
private func scaled(_ n: Int) -> Theme { Theme(size: n * 3) }
extension Theme { init(step: Int) { size = step + 1 }; public static let big = scaled(4), small = Theme(step: 2); package static let middle = [Theme(step: 6)][0] }
public enum Marks { public static let first = Key(a: Hidden().a, b: nil), all = [first.a: "one"], both = (first, scaled(1).size); public nonisolated(unsafe) static var used = Hidden().a + 1 }
public let shared = scaled(5)
public protocol Sealed<Inside>: Sendable { associatedtype Inside; var inside: Inside { get }; func mark() -> String }
extension Sealed { public func mark() -> String { "\(Self.self)" }; public func sealedAgain() -> some Sealed { Wrapped(what: self) } }
public struct Open: Sealed { public var inside: Int; public init(_ inside: Int) { self.inside = inside } }
struct Shut: Sealed { var inside: String; var pad = (1, 2) }
struct Wrapped<T: Sealed>: Sealed { var what: T; var inside: T.Inside { what.inside } }
public func sealed() -> some Sealed { Shut(inside: "shut") }
public func sealed<T: Sealed>(_ t: T) -> some Sealed { Wrapped(what: t) }
public func sealedInt() -> some Sealed<Int> { Open(5) }
public func sealedParts(_ n: Int) -> (some Sealed, [some Hashable]) { (Shut(inside: "part"), [n, n]) }
public func sealedMaybe(_ b: Bool) -> (some Sealed)? { b ? Shut(inside: "maybe") : nil }
public var sealedGlobal: some Sealed { Shut(inside: "global") }
public let sealedValue: some Sealed = Open(12)
public func squares(_ n: Int) -> some Sequence<Int> { (0..<n).lazy.map { $0 * $0 } }
public struct Safe<T: Sealed> {
    public var what: T, kept: some Sealed = Shut(inside: "kept")
    public init(_ what: T) { self.what = what }
    public var body: some Sealed { Wrapped(what: Wrapped(what: what)) }
    public subscript(i: Int) -> some Sealed { Shut(inside: "at \(i)") }
    public static func make() -> some Sealed { Shut(inside: "made") }
}
open class Vault { public init() {}; public final func first() -> some Sealed { Shut(inside: "first") }; public class func second() -> some Sealed { Open(3) } }
