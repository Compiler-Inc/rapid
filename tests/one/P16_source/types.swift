// Classes, structs, enums, their members and everything that is private somewhere.
open class Base<T> {
  public init(_ t: T) {}
  public required init(name: String, _ t: T? = nil) {}
  convenience init(short: T) { self.init(short) }
  private init(hidden: Int, _ t: T) {}
  deinit {}
  open func open(_ t: T) -> T { t }
  public func shown<U>(_ u: U, _ t: T) {}
  func inside(_ x: Int = 1) {}
  private func own() {}
  public final func last() {}
  open class func made() -> Self { fatalError() }
  public static func fixed() {}
  open var value: T { get { fatalError() } set {} }
  public var stored: Int = 0
  public private(set) var narrow: String = ""
  private var secret: [Int] = []
  public weak var other: AnyObject? = nil
  final let constant: Int = 1
  public var watched: Int = 0 { willSet {} didSet {} }
  open subscript(_ t: T, at i: Int) -> Int { 0 }
  public subscript<U: Hashable>(key key: U) -> U { get { key } set {} }
  private subscript(p p: Int) -> Int { get { 0 } set {} }
  class var shared: Int { 0 }
  public static var table: [String: Int] { [:] }
  private static var one: Int { 1 }
  open func later() async throws {}
  open func call(_ f: (T) -> T) {}
}
open class Derived: Base<Int> {
  public override init(_ t: Int) { super.init(t) }
  public required init(name: String, _ t: Int? = nil) { super.init(t!) }
  open override func open(_ t: Int) -> Int { t }
  public override func shown<U>(_ u: U, _ t: Int) {}
  override func inside(_ x: Int = 2) {}
  open override class func made() -> Self { fatalError() }
  open override var value: Int { get { 0 } set {} }
  open override subscript(_ t: Int, at i: Int) -> Int { 1 }
  open override func call(_ f: (Int) -> Int) {}
  open func own() {}
}
public final class Final { public init() {}; public func f() {}; private var x: Int = 1; public var y: Int = 2; public func use() { x += 1 } }
class Quiet { var x: Int = 0; func f(_ y: Int = 0) {}; init() {}; class Inner { func g() {}; init() {} } }
fileprivate class Secret { var x: Int = 0; func f() {}; init() {}; struct In { var z: Int = 0; func h() {} } }
public class Private { private class Deep { func f() {}; init() {} }
  fileprivate struct Shallow { private var z: Int = 0; private func g(_ p: Deep) {}; init() {}; private init(_ a: Int) {}; private subscript(_ i: Int) -> Int { get { 0 } set {} } }
  public init() {} }
extension Private.Shallow { fileprivate func touch() {}; private func only() {} }
extension Private { private func added() {}; public func shown() {}; private static func st() {} }

public actor Worker { public var x: Int = 0; public func f() {}; nonisolated public func g() {}; public init() {}; init(a: Int) async {}; private func p() {}; public static let shared: Worker = Worker(); public subscript(_ i: Int) -> Int { 0 } }

public struct Plain { public var a: Int = 1; var b: String; private var c: [Int] = []; public let d: Bool; static var e: Int = 0
  public init(b: String) { self.b = b; d = true }
  public mutating func change() {}; public consuming func away() {}; public borrowing func look() {}
  public static func + (a: Plain, b: Plain) -> Plain { a }; public static func += (a: inout Plain, b: Int) {}
  public subscript(_ i: Int, s: String = "") -> Int { get { 0 } set {} }
  public subscript() -> Int { 0 }
  public static subscript(_ i: Int) -> Int { 0 }
  public var both: Int { get { 0 } nonmutating set {} }
  public init?(maybe: Int) { nil }; public init(try: Int) throws { fatalError() } }
@frozen public struct Frozen { public var a: Int = 1; private var b: Int = 2; public init() {} }
@usableFromInline struct Usable { var a: Int = 1; @usableFromInline func f() {}; func g() {}; @usableFromInline init() {} }
public enum Many { case none, one(Int), two(x: Int, String), three((Int, Int)), f(() -> Void), rec([Many]); indirect case more(Many)
  public func f() {}; public static var s: Int = 0; public struct In { public func g() {} } }
public enum Number: Int { case a = 1, b }
public enum Empty {}
public struct Outer { public struct A { public struct B { public func f(_ a: A, _ b: B, _ c: Outer) {} } }; public enum E { case x }; public class K { public init() {}; public func f(_ o: Outer, _ e: E) {} } }
extension Outer.A.B { public func more(_ x: Self) -> Self { x } }
extension Int { public func added() -> Int { self }; public struct Nest { public func f() {} }; static var one: Int { 1 }; private func own() {} }
extension String.Index { public func added() {} }
extension Array { public func all(_ x: Element) {}; public struct In<X> { public func f(_ x: X, _ e: Element) {} } }
extension Array where Element == Int { public func ints() {} }
extension Dictionary where Value: Equatable { public func same(_ o: Self) {}; public var first2: (Key, Value)? { nil } }
extension Optional where Wrapped: Collection, Wrapped.Element == Character { public func text() {} }
extension UnsafePointer where Pointee == Int { public func p() {} }
