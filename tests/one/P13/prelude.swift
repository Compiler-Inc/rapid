// module: Swift
// The part of the library that these cases need.
@_marker public protocol Copyable {}
@_marker public protocol Escapable {}
@_marker public protocol Sendable {}
@_marker public protocol BitwiseCopyable {}
public typealias AnyObject = Builtin.AnyObject
@frozen public enum Never: Error {}
@frozen public struct Bool: Sendable {}
@frozen public struct Int: Hashable, Comparable, Sendable, ExpressibleByIntegerLiteral {
  public typealias IntegerLiteralType = Int
  public init(integerLiteral value: Int)
  public static func == (_ a: Int, _ b: Int) -> Bool
  public static func < (_ a: Int, _ b: Int) -> Bool
  public static func + (_ a: Int, _ b: Int) -> Int
  public func hash(into hasher: inout Hasher)
}
@frozen public struct String: Hashable, Sendable {
  public static func == (_ a: String, _ b: String) -> Bool
  public func hash(into hasher: inout Hasher)
}
@frozen public struct Hasher {}
@frozen public enum Optional<Wrapped> { case none, some(Wrapped) }
public protocol ExpressibleByIntegerLiteral {
  associatedtype IntegerLiteralType
  init(integerLiteral value: IntegerLiteralType)
}
public protocol Equatable { static func == (_ a: Self, _ b: Self) -> Bool }
public protocol Hashable: Equatable { func hash(into hasher: inout Hasher) }
public protocol Comparable: Equatable { static func < (_ a: Self, _ b: Self) -> Bool }
public protocol Error: Sendable {}
@frozen public struct AnyHashable {}
public protocol IteratorProtocol<Element> {
  associatedtype Element
  mutating func next() -> Element?
}
public protocol Sequence<Element> {
  associatedtype Element where Element == Iterator.Element
  associatedtype Iterator: IteratorProtocol
  func makeIterator() -> Iterator
}
extension Sequence where Self.Iterator == Self {
  public func makeIterator() -> Self
}
public protocol Collection<Element>: Sequence {
  override associatedtype Element
  override associatedtype Iterator = IndexingIterator<Self>
}
extension Collection where Self.Iterator == IndexingIterator<Self> {
  public func makeIterator() -> IndexingIterator<Self>
}
@frozen public struct IndexingIterator<Elements: Collection>: IteratorProtocol {
  public typealias Element = Elements.Element
  public mutating func next() -> Elements.Element?
}
@frozen public struct Array<Element>: Collection {
  public typealias Iterator = IndexingIterator<Array<Element>>
}
@frozen public struct Dictionary<Key: Hashable, Value> {}
@frozen public struct Set<Element: Hashable> {}
public func ~= <T: Equatable>(_ a: T, _ b: T) -> Bool
public func && (_ a: Bool, _ b: @autoclosure () throws -> Bool) rethrows -> Bool
// module: _Concurrency
public protocol Actor: AnyObject, Sendable {}
@globalActor public actor MainActor { public static let shared: MainActor }
public protocol AsyncIteratorProtocol<Element, Failure> {
  associatedtype Element
  associatedtype Failure: Error = any Error
  mutating func next() async throws -> Element?
  mutating func next(isolation actor: isolated (any Actor)?) async throws(Failure) -> Element?
}
public protocol AsyncSequence<Element, Failure> {
  associatedtype Element where Element == AsyncIterator.Element
  associatedtype Failure where Failure == AsyncIterator.Failure
  associatedtype AsyncIterator: AsyncIteratorProtocol
  func makeAsyncIterator() -> AsyncIterator
}
@frozen public struct Ticks: AsyncSequence {
  public typealias Element = Int
  public typealias Failure = Never
  public typealias AsyncIterator = TickIterator
  public func makeAsyncIterator() -> TickIterator
}
@frozen public struct TickIterator: AsyncIteratorProtocol {
  public typealias Element = Int
  public typealias Failure = Never
  public mutating func next() async -> Int?
  public mutating func next(isolation actor: isolated (any Actor)?) async throws(Never) -> Int?
}
// module: Foundation
import Swift
open class NSObject {}
open class NSError: NSObject {}
