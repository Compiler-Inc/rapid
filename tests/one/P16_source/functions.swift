// Function types and what a declaration says about itself but its name does not.
public class C { public init() {} }
public struct Failure: Error { public init() {} }
@globalActor public actor Ga { public static let shared: Ga = Ga() }

public func plain() {}
public func labels(_ a: Int, b c: String, d: Bool) -> Int { 0 }
func hidden(_ a: Int = 1, b: String = "") {}
private func mine(_ a: Int = 1) {}
fileprivate func file() { mine() }
package func pack(_ x: Int = 2) { file() }
public func given(_ x: consuming C, _ y: borrowing C, _ z: inout C, _ v: __owned C, _ w: __shared C) {}
public func givenIn(_ f: (consuming C, borrowing C, inout C, __owned C) -> Void) {}
public func sent(_ x: sending C, y: Int) {}
public func sentBack() -> sending C { C() }
public func sentBoth(_ x: sending C) async throws -> sending C { C() }
public func sentIn(_ f: (sending C) -> sending C, _ g: @escaping (Int, sending C) -> Void) {}
public func returnsSent() -> (sending C) -> sending C { { $0 } }
public func effects() async throws {}
public func typed() throws(Failure) {}
public func typedAny() throws(any Error) {}
public func never() throws(Never) {}
public func typedIn<E: Error>(_ f: () throws(E) -> Void, _ g: () throws(Failure) -> Int) throws(E) {}
public func again(_ f: () throws -> Void) rethrows {}
@Sendable public func sendable(_ x: Int) {}
@Ga public func onActor(_ f: @Ga () -> Void) {}
@Ga public func onActorAsync() async {}
nonisolated public func nowhere() {}
nonisolated(nonsending) public func caller() async {}
@concurrent public func away() async {}
public func isolatedTo(_ a: isolated Ga, _ f: (isolated Ga) -> Void) {}
public func isolatedAny(_ f: @isolated(any) () -> Void, _ g: @Sendable @Ga (Int) async -> Void) {}
public func callers(_ f: nonisolated(nonsending) () async -> Void) async {}
@discardableResult public func result() -> Int { 1 }
@inlinable public func inlinable(_ x: Int = 3) -> Int { x }
@usableFromInline func usable(_ x: Int = 3) -> Int { x }
@_transparent public func transparent() {}
@available(iOS 27, *) public func later() {}
public func conventions(_ a: @convention(c) (Int32) -> Int32, _ b: @convention(block) (Int) -> Void) {}
public func auto(_ a: @autoclosure () -> Int, _ b: @autoclosure @escaping () throws -> String) {}
public func many(_ a: Int..., b: String...) {}
public func pairs(_ a: (Int, Int)..., f: ((Int, Int)) -> Void, g: (Int, Int) -> Void, h: ((x: Int, y: Int)) -> Void) {}
public func unwrapped(_ a: Int!, _ b: [String]?) -> C! { nil }
public func metatypes(_ a: Int.Type, _ b: any Error.Type, _ c: (any Error).Type, _ d: Any.Type, _ e: C.Type) {}
public func compositions(_ a: any Hashable & AnyObject, _ b: C & Sendable, _ c: Any, _ d: AnyObject, _ e: any Error & Sendable, _ f: any Collection<Int>, _ g: any Codable) {}
public func tuples(_ a: (x: Int, Int, y: String), _ b: ((Int, Int), c: ()), _ c: ()) -> (a: Int, b: Int) { (0, 0) }
public func nested(_ f: @escaping (@escaping (Int) -> (String) -> Bool) -> () -> ()) -> (Int) -> (Int, Int) -> Void { fatalError() }
public func collections(_ a: [[Int]], _ b: [String: [String: Int?]], _ c: Int????, _ d: Set<[Int?]>) {}
public func pointers(_ a: UnsafePointer<Int8>, _ b: UnsafeMutablePointer<[Int]>?, _ c: UnsafeRawPointer, _ d: OpaquePointer) {}
public func opaque() -> some Hashable { 1 }
public func opaques() -> (some Hashable, [some Equatable])? { (1, [2]) as (Int, [Int])? }
public func opaqueIn(_ a: some Hashable, _ b: [some Collection<Int>]) -> some Equatable { 1 }
public func größe(名前: String, naïveCafé: Int) {}
public func `a b`(`x y`: Int) {}

infix operator <=>? : ComparisonPrecedence
prefix operator √
postfix operator ⟪
extension C {
  public static func <=>? (a: C, b: C) -> Bool { true }
  public static prefix func √ (a: C) -> C { a }
  public static postfix func ⟪ (a: C) -> C { a }
  public static func == <T>(a: C, b: T) -> Bool { true }
}
prefix func √ (a: [Int]) -> Int { 0 }

public var number: Int = 1
public let constant: String = ""
var inside: [Int] = []
private var own: Int = 1
public private(set) var half: Int = 1
public var function: (Int, Int) -> Void = { _, _ in }
public var sentFunction: (sending C) -> sending C = { $0 }
public var computed: Int { get { own } set { own = newValue } }
public var throwing: Int { get async throws { 1 } }
@Ga public var isolated: Int = 0
public func `a.b`(_ `x y`: Int, `for`: Int, `1 é`: Int) -> (`q r`: Int, `2`: Int) { fatalError() }
public struct `T s` { public init() {}; public struct `Inner one` {}; public var `v 1`: Int { 0 } }
public func `é`(`class`: Int) {}
public func `a  b `() {}
public var passing: (sending C, consuming C, inout C, Int) -> sending C = { a, _, _, _ in a }
public var giving: () -> sending C = { C() }
public var inner: (sending C) -> ((sending C) -> sending C) = { _ in { $0 } }
public var maybe: ((sending C) -> sending C)? = nil
public func primary(_ a: any BidirectionalCollection<Int>, _ b: any RandomAccessCollection<[any Sequence<Int>]>) {}
public protocol Again<Element>: Collection {}
public protocol Afresh<Element>: Collection { associatedtype Element }
public protocol Both<Element>: IteratorProtocol, Sequence {}
public func primaries(_ a: any Again<Int>, _ b: any Afresh<Int>, _ c: any Both<Int>, _ d: any Again<Int> & Sendable) {}
public func primaries<T: Sequence>(_ t: T, _ a: any Again<T.Element>) -> any Collection<T> { fatalError() }
