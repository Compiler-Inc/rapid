// The part of the standard library that the probes use: what its protocols demand, and the types that conform.
public protocol Copyable {}
public protocol Escapable {}
@_marker public protocol Sendable {}
@_marker public protocol BitwiseCopyable {}
@_marker public protocol SendableMetatype {}
public protocol Error: Sendable {}
public protocol Equatable {}
public protocol Hashable: Equatable {}
public protocol Comparable: Equatable {}
public protocol Encodable {}
public protocol Decodable {}
public typealias Codable = Decodable & Encodable
public protocol CustomStringConvertible {}
public protocol CustomDebugStringConvertible {}
public protocol LosslessStringConvertible: CustomStringConvertible {}
public protocol TextOutputStreamable {}
public protocol CVarArg {}
public protocol RandomNumberGenerator {}
public protocol CaseIterable { associatedtype AllCases: Collection where AllCases.Element == Self }
public protocol RawRepresentable<RawValue> { associatedtype RawValue }
public protocol Identifiable<ID> { associatedtype ID: Hashable }
public protocol CodingKey: CustomDebugStringConvertible, CustomStringConvertible, Sendable {}
public protocol ExpressibleByIntegerLiteral { associatedtype IntegerLiteralType }
public protocol ExpressibleByFloatLiteral { associatedtype FloatLiteralType }
public protocol ExpressibleByUnicodeScalarLiteral { associatedtype UnicodeScalarLiteralType }
public protocol ExpressibleByExtendedGraphemeClusterLiteral: ExpressibleByUnicodeScalarLiteral { associatedtype ExtendedGraphemeClusterLiteralType }
public protocol ExpressibleByStringLiteral: ExpressibleByExtendedGraphemeClusterLiteral { associatedtype StringLiteralType }
public protocol ExpressibleByStringInterpolation: ExpressibleByStringLiteral {}
public protocol ExpressibleByArrayLiteral { associatedtype ArrayLiteralElement }

public protocol IteratorProtocol<Element> { associatedtype Element }
public protocol Sequence<Element> {
  associatedtype Element
  associatedtype Iterator: IteratorProtocol where Iterator.Element == Element
}
public protocol Collection<Element>: Sequence {
  associatedtype Element
  associatedtype Index: Comparable
  associatedtype Iterator
  associatedtype SubSequence: Collection where SubSequence.Index == Index, Element == SubSequence.Element, SubSequence.SubSequence == SubSequence
  associatedtype Indices: Collection where Indices.Element == Index, Indices.Index == Index, Indices.SubSequence == Indices
}
public protocol BidirectionalCollection<Element>: Collection where Indices: BidirectionalCollection, SubSequence: BidirectionalCollection {
  associatedtype Element
  associatedtype Index
  associatedtype SubSequence
  associatedtype Indices
}
public protocol RandomAccessCollection<Element>: BidirectionalCollection where Indices: RandomAccessCollection, SubSequence: RandomAccessCollection {
  associatedtype Element
  associatedtype Index
  associatedtype SubSequence
  associatedtype Indices
}
public protocol MutableCollection<Element>: Collection where SubSequence: MutableCollection {
  associatedtype Element
  associatedtype Index
  associatedtype SubSequence
}
public protocol RangeReplaceableCollection<Element>: Collection where SubSequence: RangeReplaceableCollection {
  associatedtype SubSequence
}
public protocol LazySequenceProtocol: Sequence { associatedtype Elements: Sequence where Elements.Element == Element }
public protocol SetAlgebra<Element>: Equatable, ExpressibleByArrayLiteral { associatedtype Element }
public protocol OptionSet: RawRepresentable, SetAlgebra where Element == Self {}

public protocol AdditiveArithmetic: Equatable {}
public protocol Numeric: AdditiveArithmetic, ExpressibleByIntegerLiteral { associatedtype Magnitude: Comparable, Numeric }
public protocol SignedNumeric: Numeric {}
public protocol Strideable<Stride>: Comparable { associatedtype Stride: Comparable, SignedNumeric }
public protocol BinaryInteger: CustomStringConvertible, Hashable, Numeric, Strideable where Magnitude: BinaryInteger, Magnitude.Magnitude == Magnitude {
  associatedtype Words: RandomAccessCollection where Words.Element == UInt, Words.Index == Int
}
public protocol FixedWidthInteger: BinaryInteger, LosslessStringConvertible where Magnitude: FixedWidthInteger, Magnitude: UnsignedInteger, Stride: FixedWidthInteger, Stride: SignedInteger {}
public protocol SignedInteger: BinaryInteger, SignedNumeric {}
public protocol UnsignedInteger: BinaryInteger {}
public protocol FloatingPoint: Hashable, SignedNumeric, Strideable where Magnitude == Self { associatedtype Exponent: SignedInteger }
public protocol BinaryFloatingPoint: ExpressibleByFloatLiteral, FloatingPoint {
  associatedtype RawSignificand: UnsignedInteger
  associatedtype RawExponent: UnsignedInteger
}
public protocol RangeExpression<Bound> { associatedtype Bound: Comparable }
public protocol StringProtocol: BidirectionalCollection, Comparable, ExpressibleByStringInterpolation, Hashable, LosslessStringConvertible, TextOutputStreamable where Element == Character, Index == String.Index, SubSequence: StringProtocol {}

public protocol AnyActor: AnyObject, Sendable {}
public protocol Actor: AnyObject, Sendable {}
public protocol Executor: AnyObject, Sendable {}
public protocol SerialExecutor: Executor {}
public protocol GlobalActor { associatedtype ActorType: Actor }
public protocol AsyncIteratorProtocol<Element, Failure> { associatedtype Element; associatedtype Failure: Error }
public protocol AsyncSequence<Element, Failure> {
  associatedtype AsyncIterator: AsyncIteratorProtocol where AsyncIterator.Element == Element, AsyncIterator.Failure == Failure
  associatedtype Element
  associatedtype Failure
}
public protocol DurationProtocol: AdditiveArithmetic, Comparable, Sendable {}
public protocol InstantProtocol<Duration>: Comparable, Hashable, Sendable { associatedtype Duration: DurationProtocol }
public protocol Clock<Duration>: Sendable {
  associatedtype Duration
  associatedtype Instant: InstantProtocol where Instant.Duration == Duration
}

public enum Never: Error, Hashable, Comparable {}
public struct Bool: Hashable, Sendable {}
public struct Hasher {}
public struct Int: FixedWidthInteger, SignedInteger, Sendable, Codable {
  public typealias Magnitude = UInt
  public typealias Stride = Int
  public typealias Words = Array<UInt>
  public typealias IntegerLiteralType = Int
}
public struct UInt: FixedWidthInteger, UnsignedInteger, Sendable, Codable {
  public typealias Magnitude = UInt
  public typealias Stride = Int
  public typealias Words = Array<UInt>
  public typealias IntegerLiteralType = UInt
}
public struct Character: Hashable, Comparable, Sendable {}
public struct String: StringProtocol, Sendable, Codable {
  public struct Index: Hashable, Comparable, Sendable {}
  public struct Iterator: IteratorProtocol { public typealias Element = Character }
  public typealias UnicodeScalarLiteralType = String
  public typealias ExtendedGraphemeClusterLiteralType = String
  public typealias StringLiteralType = String
  public typealias Element = Character
  public typealias SubSequence = Substring
  public typealias Indices = DefaultIndices<String>
}
public struct Substring: StringProtocol, Sendable {
  public typealias UnicodeScalarLiteralType = String
  public typealias ExtendedGraphemeClusterLiteralType = String
  public typealias StringLiteralType = String
  public typealias Index = String.Index
  public typealias Iterator = IndexingIterator<Substring>
  public typealias Element = Character
  public typealias SubSequence = Substring
  public typealias Indices = DefaultIndices<Substring>
}
public struct IndexingIterator<Elements: Collection>: IteratorProtocol { public typealias Element = Elements.Element }
public struct DefaultIndices<Elements: Collection>: Collection {
  public typealias Element = Elements.Index
  public typealias Index = Elements.Index
  public typealias Iterator = IndexingIterator<DefaultIndices<Elements>>
  public typealias SubSequence = DefaultIndices<Elements>
  public typealias Indices = DefaultIndices<Elements>
}
extension DefaultIndices: BidirectionalCollection where Elements: BidirectionalCollection {}
extension DefaultIndices: RandomAccessCollection where Elements: RandomAccessCollection {}
public enum Optional<Wrapped: ~Copyable>: ~Copyable { case none, some(Wrapped) }
extension Optional: Copyable where Wrapped: Copyable {}
extension Optional: Sendable where Wrapped: Sendable {}
extension Optional: Equatable where Wrapped: Equatable {}
extension Optional: Hashable where Wrapped: Hashable {}
public enum Result<Success, Failure: Error> {}
public struct Array<Element>: RandomAccessCollection, MutableCollection, RangeReplaceableCollection {
  public typealias Index = Int
  public typealias Iterator = IndexingIterator<Array<Element>>
  public typealias SubSequence = ArraySlice<Element>
  public typealias Indices = Range<Int>
}
extension Array: Equatable where Element: Equatable {}
extension Array: Hashable where Element: Hashable {}
extension Array: Sendable where Element: Sendable {}
public struct ArraySlice<Element>: RandomAccessCollection, MutableCollection, RangeReplaceableCollection {
  public typealias Index = Int
  public typealias Iterator = IndexingIterator<ArraySlice<Element>>
  public typealias SubSequence = ArraySlice<Element>
  public typealias Indices = Range<Int>
}
public struct Range<Bound: Comparable>: RangeExpression {}
extension Range: Sequence where Bound: Strideable, Bound.Stride: SignedInteger {
  public typealias Element = Bound
  public typealias Iterator = IndexingIterator<Range<Bound>>
}
extension Range: Collection, BidirectionalCollection, RandomAccessCollection where Bound: Strideable, Bound.Stride: SignedInteger {
  public typealias Index = Bound
  public typealias SubSequence = Range<Bound>
  public typealias Indices = Range<Bound>
}
public struct Dictionary<Key: Hashable, Value>: Collection {
  public struct Index: Hashable, Comparable {}
  public typealias Element = (key: Key, value: Value)
  public typealias Iterator = IndexingIterator<Dictionary<Key, Value>>
  public typealias SubSequence = Slice<Dictionary<Key, Value>>
  public typealias Indices = DefaultIndices<Dictionary<Key, Value>>
}
extension Dictionary: Equatable where Value: Equatable {}
public struct Slice<Base: Collection>: Collection {
  public typealias Element = Base.Element
  public typealias Index = Base.Index
  public typealias Iterator = IndexingIterator<Slice<Base>>
  public typealias SubSequence = Slice<Base>
  public typealias Indices = Base.Indices
}
public struct Set<Element: Hashable>: Equatable {}
public struct InlineArray<let count: Int, Element> {}
