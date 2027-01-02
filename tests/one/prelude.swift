// prelude.swift: a small library for the tests of one/, read by dcl_add_prelude. It is written by hand and holds
// declarations only, in the form of a module interface: no bodies. What is here has the names, labels, types and
// attributes of the real library; what is missing is missing. It has every declaration of DCL_KNOWN_TYPES and
// DCL_KNOWN_MEMBERS in one/dcl.h (tests/one/P03/test_known.c). Stored properties appear where a type is frozen, since
// layouts follow from them.
//
// A line `// module: Name` starts a module, `, in symbols Other` says what symbols call it. Nothing before the first is read.

// module: Swift
public typealias AnyObject = Builtin.AnyObject
public typealias Void = ()
public typealias AnyClass = AnyObject.Type
public typealias Codable = Decodable & Encodable
public typealias IntegerLiteralType = Int
public typealias FloatLiteralType = Double
public typealias BooleanLiteralType = Bool
public typealias StringLiteralType = String

infix operator + : AdditionPrecedence
infix operator - : AdditionPrecedence
infix operator &+ : AdditionPrecedence
infix operator &- : AdditionPrecedence
infix operator | : AdditionPrecedence
infix operator ^ : AdditionPrecedence
infix operator * : MultiplicationPrecedence
infix operator / : MultiplicationPrecedence
infix operator % : MultiplicationPrecedence
infix operator &* : MultiplicationPrecedence
infix operator & : MultiplicationPrecedence
infix operator << : BitwiseShiftPrecedence
infix operator >> : BitwiseShiftPrecedence
infix operator == : ComparisonPrecedence
infix operator != : ComparisonPrecedence
infix operator === : ComparisonPrecedence
infix operator !== : ComparisonPrecedence
infix operator < : ComparisonPrecedence
infix operator <= : ComparisonPrecedence
infix operator > : ComparisonPrecedence
infix operator >= : ComparisonPrecedence
infix operator ~= : ComparisonPrecedence
infix operator && : LogicalConjunctionPrecedence
infix operator || : LogicalDisjunctionPrecedence
infix operator ?? : NilCoalescingPrecedence
infix operator ... : RangeFormationPrecedence
infix operator ..< : RangeFormationPrecedence
infix operator += : AssignmentPrecedence
infix operator -= : AssignmentPrecedence
infix operator *= : AssignmentPrecedence
infix operator /= : AssignmentPrecedence
infix operator %= : AssignmentPrecedence
prefix operator !
prefix operator -
prefix operator +
prefix operator ~
prefix operator ...
prefix operator ..<
postfix operator ...

precedencegroup AssignmentPrecedence { assignment: true associativity: right }
precedencegroup FunctionArrowPrecedence { associativity: right higherThan: AssignmentPrecedence }
precedencegroup TernaryPrecedence { associativity: right higherThan: FunctionArrowPrecedence }
precedencegroup DefaultPrecedence { higherThan: TernaryPrecedence }
precedencegroup LogicalDisjunctionPrecedence { associativity: left higherThan: TernaryPrecedence }
precedencegroup LogicalConjunctionPrecedence { associativity: left higherThan: LogicalDisjunctionPrecedence }
precedencegroup ComparisonPrecedence { higherThan: LogicalConjunctionPrecedence }
precedencegroup NilCoalescingPrecedence { associativity: right higherThan: ComparisonPrecedence }
precedencegroup CastingPrecedence { higherThan: NilCoalescingPrecedence }
precedencegroup RangeFormationPrecedence { higherThan: CastingPrecedence }
precedencegroup AdditionPrecedence { associativity: left higherThan: RangeFormationPrecedence }
precedencegroup MultiplicationPrecedence { associativity: left higherThan: AdditionPrecedence }
precedencegroup BitwiseShiftPrecedence { higherThan: MultiplicationPrecedence }

@_marker public protocol Copyable: ~Escapable {}
@_marker public protocol Escapable: ~Copyable {}
@_marker public protocol BitwiseCopyable: ~Escapable {}
@_marker public protocol SendableMetatype: ~Copyable, ~Escapable {}
@_marker public protocol Sendable: SendableMetatype, ~Copyable, ~Escapable {}

public protocol Equatable: ~Copyable, ~Escapable {
  static func == (lhs: borrowing Self, rhs: borrowing Self) -> Bool
}
extension Equatable where Self: ~Copyable, Self: ~Escapable {
  @_transparent public static func != (lhs: borrowing Self, rhs: borrowing Self) -> Bool
}
public protocol Comparable: Equatable, ~Copyable, ~Escapable {
  static func < (lhs: borrowing Self, rhs: borrowing Self) -> Bool
  static func <= (lhs: borrowing Self, rhs: borrowing Self) -> Bool
  static func >= (lhs: borrowing Self, rhs: borrowing Self) -> Bool
  static func > (lhs: borrowing Self, rhs: borrowing Self) -> Bool
}
extension Comparable where Self: ~Copyable, Self: ~Escapable {
  @inlinable public static func > (lhs: borrowing Self, rhs: borrowing Self) -> Bool
  @inlinable public static func <= (lhs: borrowing Self, rhs: borrowing Self) -> Bool
  @inlinable public static func >= (lhs: borrowing Self, rhs: borrowing Self) -> Bool
}
public protocol Hashable: Equatable, ~Copyable, ~Escapable {
  var hashValue: Int { get }
  func hash(into hasher: inout Hasher)
  func _rawHashValue(seed: Int) -> Int
}
extension Hashable where Self: ~Copyable, Self: ~Escapable {
  @inlinable public func _rawHashValue(seed: Int) -> Int
}
@frozen public struct Hasher {
  internal var _core: _Core
  @frozen internal struct _Core {
    internal var _buffer: UInt64
    internal var _state: (UInt64, UInt64, UInt64, UInt64)
  }
  public init()
  public mutating func combine<H>(_ value: H) where H: Hashable
  public __consuming func finalize() -> Int
}
@frozen public struct AnyHashable {
  internal var _box: any _AnyHashableBox
  public init<H>(_ base: H) where H: Hashable
  public var base: Any { get }
}
public protocol _AnyHashableBox {
  var _canonicalBox: any _AnyHashableBox { get }
}
extension AnyHashable: Equatable {
  public static func == (lhs: AnyHashable, rhs: AnyHashable) -> Bool
}
extension AnyHashable: Hashable {
  public var hashValue: Int { get }
  public func hash(into hasher: inout Hasher)
}
public protocol Identifiable<ID> {
  associatedtype ID: Hashable
  var id: ID { get }
}
extension Identifiable where Self: AnyObject {
  public var id: ObjectIdentifier { get }
}
@frozen public struct ObjectIdentifier: Sendable {
  internal let _value: Builtin.RawPointer
  public init(_ x: AnyObject)
  public init(_ x: any Any.Type)
}
extension ObjectIdentifier: Equatable, Comparable, Hashable {
  public static func == (x: ObjectIdentifier, y: ObjectIdentifier) -> Bool
  public static func < (lhs: ObjectIdentifier, rhs: ObjectIdentifier) -> Bool
  public func hash(into hasher: inout Hasher)
  public var hashValue: Int { get }
}

public protocol Error: Sendable {
  var _domain: String { get }
  var _code: Int { get }
  var _userInfo: AnyObject? { get }
  func _getEmbeddedNSError() -> AnyObject?
}
extension Error {
  public var _domain: String { get }
  public var _code: Int { get }
  public var _userInfo: AnyObject? { get }
  public func _getEmbeddedNSError() -> AnyObject?
}

public protocol RawRepresentable<RawValue> {
  associatedtype RawValue
  init?(rawValue: RawValue)
  var rawValue: RawValue { get }
}
extension RawRepresentable where Self: Hashable, Self.RawValue: Hashable {
  @inlinable public var hashValue: Int { get }
  @inlinable public func hash(into hasher: inout Hasher)
  @inlinable public func _rawHashValue(seed: Int) -> Int
}
@inlinable public func == <T>(lhs: T, rhs: T) -> Bool where T: RawRepresentable, T.RawValue: Equatable
@inlinable public func != <T>(lhs: T, rhs: T) -> Bool where T: RawRepresentable, T.RawValue: Equatable
public protocol CaseIterable {
  associatedtype AllCases: Collection = [Self] where Self == AllCases.Element
  static var allCases: AllCases { get }
}
public protocol CustomStringConvertible {
  var description: String { get }
}
public protocol CustomDebugStringConvertible {
  var debugDescription: String { get }
}
public protocol LosslessStringConvertible: CustomStringConvertible {
  init?(_ description: String)
}
public protocol TextOutputStream {
  mutating func write(_ string: String)
}

public protocol Encoder {
  var codingPath: [any CodingKey] { get }
  func container<Key>(keyedBy type: Key.Type) -> KeyedEncodingContainer<Key> where Key: CodingKey
  func singleValueContainer() -> any SingleValueEncodingContainer
}
public protocol Decoder {
  var codingPath: [any CodingKey] { get }
  func container<Key>(keyedBy type: Key.Type) throws -> KeyedDecodingContainer<Key> where Key: CodingKey
  func singleValueContainer() throws -> any SingleValueDecodingContainer
}
public protocol Encodable {
  func encode(to encoder: any Encoder) throws
}
public protocol Decodable {
  init(from decoder: any Decoder) throws
}
extension RawRepresentable where Self.RawValue == String, Self: Encodable {
  public func encode(to encoder: any Encoder) throws
}
extension RawRepresentable where Self.RawValue == String, Self: Decodable {
  public init(from decoder: any Decoder) throws
}
extension RawRepresentable where Self.RawValue == Int, Self: Encodable {
  public func encode(to encoder: any Encoder) throws
}
extension RawRepresentable where Self.RawValue == Int, Self: Decodable {
  public init(from decoder: any Decoder) throws
}
public protocol CodingKey: CustomDebugStringConvertible, CustomStringConvertible, Sendable {
  var stringValue: String { get }
  init?(stringValue: String)
  var intValue: Int? { get }
  init?(intValue: Int)
}
extension CodingKey {
  public var description: String { get }
  public var debugDescription: String { get }
}
extension CodingKey where Self: RawRepresentable, Self.RawValue == String {
  public var stringValue: String { get }
  public init?(stringValue: String)
  public var intValue: Int? { get }
  public init?(intValue: Int)
}
public struct KeyedEncodingContainer<K> where K: CodingKey {
  public typealias Key = K
  public mutating func encode<T>(_ value: T, forKey key: KeyedEncodingContainer<K>.Key) throws where T: Encodable
  public mutating func encodeIfPresent<T>(_ value: T?, forKey key: KeyedEncodingContainer<K>.Key) throws where T: Encodable
}
public struct KeyedDecodingContainer<K> where K: CodingKey {
  public typealias Key = K
  public func contains(_ key: KeyedDecodingContainer<K>.Key) -> Bool
  public func decode<T>(_ type: T.Type, forKey key: KeyedDecodingContainer<K>.Key) throws -> T where T: Decodable
  public func decodeIfPresent<T>(_ type: T.Type, forKey key: KeyedDecodingContainer<K>.Key) throws -> T? where T: Decodable
}
public protocol SingleValueEncodingContainer {
  mutating func encode<T>(_ value: T) throws where T: Encodable
}
public protocol SingleValueDecodingContainer {
  func decode<T>(_ type: T.Type) throws -> T where T: Decodable
}

public protocol ExpressibleByNilLiteral: ~Copyable, ~Escapable {
  init(nilLiteral: ())
}
public protocol _ExpressibleByBuiltinIntegerLiteral {
  init(_builtinIntegerLiteral value: Builtin.IntLiteral)
}
public protocol ExpressibleByIntegerLiteral {
  associatedtype IntegerLiteralType: _ExpressibleByBuiltinIntegerLiteral
  init(integerLiteral value: IntegerLiteralType)
}
public protocol _ExpressibleByBuiltinFloatLiteral {
  init(_builtinFloatLiteral value: Builtin.FPIEEE64)
}
public protocol ExpressibleByFloatLiteral {
  associatedtype FloatLiteralType: _ExpressibleByBuiltinFloatLiteral
  init(floatLiteral value: FloatLiteralType)
}
public protocol _ExpressibleByBuiltinBooleanLiteral {
  init(_builtinBooleanLiteral value: Builtin.Int1)
}
public protocol ExpressibleByBooleanLiteral {
  associatedtype BooleanLiteralType: _ExpressibleByBuiltinBooleanLiteral
  init(booleanLiteral value: BooleanLiteralType)
}
public protocol _ExpressibleByBuiltinUnicodeScalarLiteral {
  init(_builtinUnicodeScalarLiteral value: Builtin.Int32)
}
public protocol ExpressibleByUnicodeScalarLiteral {
  associatedtype UnicodeScalarLiteralType: _ExpressibleByBuiltinUnicodeScalarLiteral
  init(unicodeScalarLiteral value: UnicodeScalarLiteralType)
}
public protocol _ExpressibleByBuiltinExtendedGraphemeClusterLiteral: _ExpressibleByBuiltinUnicodeScalarLiteral {
  init(_builtinExtendedGraphemeClusterLiteral start: Builtin.RawPointer, utf8CodeUnitCount: Builtin.Word, isASCII: Builtin.Int1)
}
public protocol ExpressibleByExtendedGraphemeClusterLiteral: ExpressibleByUnicodeScalarLiteral {
  associatedtype ExtendedGraphemeClusterLiteralType: _ExpressibleByBuiltinExtendedGraphemeClusterLiteral
  init(extendedGraphemeClusterLiteral value: ExtendedGraphemeClusterLiteralType)
}
public protocol _ExpressibleByBuiltinStringLiteral: _ExpressibleByBuiltinExtendedGraphemeClusterLiteral {
  init(_builtinStringLiteral start: Builtin.RawPointer, utf8CodeUnitCount: Builtin.Word, isASCII: Builtin.Int1)
}
public protocol ExpressibleByStringLiteral: ExpressibleByExtendedGraphemeClusterLiteral {
  associatedtype StringLiteralType: _ExpressibleByBuiltinStringLiteral
  init(stringLiteral value: StringLiteralType)
}
extension ExpressibleByStringLiteral where Self.ExtendedGraphemeClusterLiteralType == Self.StringLiteralType {
  @_transparent public init(extendedGraphemeClusterLiteral value: Self.StringLiteralType)
}
extension ExpressibleByExtendedGraphemeClusterLiteral where Self.ExtendedGraphemeClusterLiteralType == Self.UnicodeScalarLiteralType {
  @_transparent public init(unicodeScalarLiteral value: Self.ExtendedGraphemeClusterLiteralType)
}
public protocol ExpressibleByArrayLiteral {
  associatedtype ArrayLiteralElement
  init(arrayLiteral elements: ArrayLiteralElement...)
}
public protocol ExpressibleByDictionaryLiteral {
  associatedtype Key
  associatedtype Value
  init(dictionaryLiteral elements: (Key, Value)...)
}
public protocol StringInterpolationProtocol {
  associatedtype StringLiteralType: _ExpressibleByBuiltinStringLiteral
  init(literalCapacity: Int, interpolationCount: Int)
  mutating func appendLiteral(_ literal: StringLiteralType)
}
public protocol ExpressibleByStringInterpolation: ExpressibleByStringLiteral {
  associatedtype StringInterpolation: StringInterpolationProtocol = DefaultStringInterpolation where StringLiteralType == StringInterpolation.StringLiteralType
  init(stringInterpolation: StringInterpolation)
}
extension ExpressibleByStringInterpolation where Self.StringInterpolation == DefaultStringInterpolation {
  public init(stringInterpolation: DefaultStringInterpolation)
}
@frozen public struct DefaultStringInterpolation: StringInterpolationProtocol, Sendable {
  public typealias StringLiteralType = String
  internal var _storage: String
  @inlinable public init(literalCapacity: Int, interpolationCount: Int)
  @inlinable public mutating func appendLiteral(_ literal: String)
  @inlinable public mutating func appendInterpolation<T>(_ value: T) where T: CustomStringConvertible, T: TextOutputStreamable
  @inlinable public mutating func appendInterpolation<T>(_ value: T) where T: TextOutputStreamable
  @inlinable public mutating func appendInterpolation<T>(_ value: T) where T: CustomStringConvertible
  @inlinable public mutating func appendInterpolation<T>(_ value: T)
  @_alwaysEmitIntoClient public mutating func appendInterpolation(_ value: any Any.Type)
  @inlinable internal __consuming func make() -> String
}
public protocol TextOutputStreamable {
  func write<Target>(to target: inout Target) where Target: TextOutputStream
}

public protocol AdditiveArithmetic: Equatable {
  static var zero: Self { get }
  static func + (lhs: Self, rhs: Self) -> Self
  static func += (lhs: inout Self, rhs: Self)
  static func - (lhs: Self, rhs: Self) -> Self
  static func -= (lhs: inout Self, rhs: Self)
}
public protocol Numeric: AdditiveArithmetic, ExpressibleByIntegerLiteral {
  init?<T>(exactly source: T) where T: BinaryInteger
  associatedtype Magnitude: Comparable, Numeric
  var magnitude: Magnitude { get }
  static func * (lhs: Self, rhs: Self) -> Self
  static func *= (lhs: inout Self, rhs: Self)
}
public protocol SignedNumeric: Numeric {
  static prefix func - (operand: Self) -> Self
  mutating func negate()
}
public protocol Strideable<Stride>: Comparable {
  associatedtype Stride: Comparable, SignedNumeric
  func distance(to other: Self) -> Stride
  func advanced(by n: Stride) -> Self
}
public protocol BinaryInteger: CustomStringConvertible, Hashable, Numeric, Strideable where Magnitude: BinaryInteger, Magnitude == Magnitude.Magnitude {
  static var isSigned: Bool { get }
  init<T>(_ source: T) where T: BinaryInteger
  static func / (lhs: Self, rhs: Self) -> Self
  static func % (lhs: Self, rhs: Self) -> Self
}
public protocol FixedWidthInteger: BinaryInteger, LosslessStringConvertible where Magnitude: FixedWidthInteger, Magnitude: UnsignedInteger, Stride: FixedWidthInteger, Stride: SignedInteger {
  static var bitWidth: Int { get }
  static var max: Self { get }
  static var min: Self { get }
}
public protocol SignedInteger: BinaryInteger, SignedNumeric {}
public protocol UnsignedInteger: BinaryInteger {}
public protocol FloatingPoint: Hashable, SignedNumeric, Strideable where Self == Magnitude {
  static func / (lhs: Self, rhs: Self) -> Self
  func squareRoot() -> Self
}
public protocol BinaryFloatingPoint: ExpressibleByFloatLiteral, FloatingPoint {}

@frozen public struct Bool: Sendable {
  internal var _value: Builtin.Int1
  @_transparent public init()
  @_transparent public init(_ _v: Builtin.Int1)
  @inlinable public init(_ value: Bool)
  @inlinable public mutating func toggle()
}
extension Bool: _ExpressibleByBuiltinBooleanLiteral, ExpressibleByBooleanLiteral {
  @_transparent public init(_builtinBooleanLiteral value: Builtin.Int1)
  @_transparent public init(booleanLiteral value: Bool)
}
extension Bool: CustomStringConvertible {
  public var description: String { get }
}
extension Bool: Equatable, Hashable {
  @_transparent public static func == (lhs: Bool, rhs: Bool) -> Bool
  @inlinable public func hash(into hasher: inout Hasher)
  public var hashValue: Int { get }
}
extension Bool {
  @_transparent public static prefix func ! (a: Bool) -> Bool
  @_transparent public static func && (lhs: Bool, rhs: @autoclosure () throws -> Bool) rethrows -> Bool
  @_transparent public static func || (lhs: Bool, rhs: @autoclosure () throws -> Bool) rethrows -> Bool
}
extension Bool: Codable {
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
}

@frozen public struct Int: FixedWidthInteger, SignedInteger, _ExpressibleByBuiltinIntegerLiteral, Codable, Sendable {
  public typealias IntegerLiteralType = Int
  public typealias Magnitude = UInt
  public typealias Stride = Int
  public var _value: Builtin.Int64
  @_transparent public init(_builtinIntegerLiteral x: Builtin.IntLiteral)
  @_transparent public init(_ _value: Builtin.Int64)
  @_transparent public init(integerLiteral value: Int)
  @inlinable public init<T>(_ source: T) where T: BinaryInteger
  @inlinable public init?<T>(exactly source: T) where T: BinaryInteger
  @inlinable public init(_ source: Double)
  @inlinable public init?(_ description: String)
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
  @_transparent public static var zero: Int { get }
  @_transparent public static var isSigned: Bool { get }
  @_transparent public static var bitWidth: Int { get }
  @_transparent public static var max: Int { get }
  @_transparent public static var min: Int { get }
  public var magnitude: UInt { @_transparent get }
  public var description: String { get }
  public var hashValue: Int { @inlinable get }
  @inlinable public func hash(into hasher: inout Hasher)
  @inlinable public func distance(to other: Int) -> Int
  @inlinable public func advanced(by n: Int) -> Int
  @_transparent public static func == (lhs: Int, rhs: Int) -> Bool
  @_transparent public static func != (lhs: Int, rhs: Int) -> Bool
  @_transparent public static func < (lhs: Int, rhs: Int) -> Bool
  @_transparent public static func <= (lhs: Int, rhs: Int) -> Bool
  @_transparent public static func >= (lhs: Int, rhs: Int) -> Bool
  @_transparent public static func > (lhs: Int, rhs: Int) -> Bool
  @_transparent public static func + (lhs: Int, rhs: Int) -> Int
  @_transparent public static func += (lhs: inout Int, rhs: Int)
  @_transparent public static func - (lhs: Int, rhs: Int) -> Int
  @_transparent public static func -= (lhs: inout Int, rhs: Int)
  @_transparent public static func * (lhs: Int, rhs: Int) -> Int
  @_transparent public static func *= (lhs: inout Int, rhs: Int)
  @_transparent public static func / (lhs: Int, rhs: Int) -> Int
  @_transparent public static func /= (lhs: inout Int, rhs: Int)
  @_transparent public static func % (lhs: Int, rhs: Int) -> Int
  @_transparent public static func %= (lhs: inout Int, rhs: Int)
  @_transparent public static func & (lhs: Int, rhs: Int) -> Int
  @_transparent public static func | (lhs: Int, rhs: Int) -> Int
  @_transparent public static func ^ (lhs: Int, rhs: Int) -> Int
  @_transparent public static func &+ (lhs: Int, rhs: Int) -> Int
  @_transparent public static func &- (lhs: Int, rhs: Int) -> Int
  @_transparent public static func &* (lhs: Int, rhs: Int) -> Int
  @_transparent public static prefix func - (operand: Int) -> Int
  @_transparent public mutating func negate()
}

@frozen public struct UInt: FixedWidthInteger, UnsignedInteger, _ExpressibleByBuiltinIntegerLiteral, Codable, Sendable {
  public typealias IntegerLiteralType = UInt
  public typealias Magnitude = UInt
  public typealias Stride = Int
  public var _value: Builtin.Int64
  @_transparent public init(_builtinIntegerLiteral x: Builtin.IntLiteral)
  @_transparent public init(_ _value: Builtin.Int64)
  @_transparent public init(integerLiteral value: UInt)
  @inlinable public init<T>(_ source: T) where T: BinaryInteger
  @inlinable public init?<T>(exactly source: T) where T: BinaryInteger
  @inlinable public init(_ source: Double)
  @inlinable public init?(_ description: String)
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
  @_transparent public static var zero: UInt { get }
  @_transparent public static var isSigned: Bool { get }
  @_transparent public static var bitWidth: Int { get }
  @_transparent public static var max: UInt { get }
  @_transparent public static var min: UInt { get }
  public var magnitude: UInt { @_transparent get }
  public var description: String { get }
  public var hashValue: Int { @inlinable get }
  @inlinable public func hash(into hasher: inout Hasher)
  @inlinable public func distance(to other: UInt) -> Int
  @inlinable public func advanced(by n: Int) -> UInt
  @_transparent public static func == (lhs: UInt, rhs: UInt) -> Bool
  @_transparent public static func != (lhs: UInt, rhs: UInt) -> Bool
  @_transparent public static func < (lhs: UInt, rhs: UInt) -> Bool
  @_transparent public static func <= (lhs: UInt, rhs: UInt) -> Bool
  @_transparent public static func >= (lhs: UInt, rhs: UInt) -> Bool
  @_transparent public static func > (lhs: UInt, rhs: UInt) -> Bool
  @_transparent public static func + (lhs: UInt, rhs: UInt) -> UInt
  @_transparent public static func += (lhs: inout UInt, rhs: UInt)
  @_transparent public static func - (lhs: UInt, rhs: UInt) -> UInt
  @_transparent public static func -= (lhs: inout UInt, rhs: UInt)
  @_transparent public static func * (lhs: UInt, rhs: UInt) -> UInt
  @_transparent public static func *= (lhs: inout UInt, rhs: UInt)
  @_transparent public static func / (lhs: UInt, rhs: UInt) -> UInt
  @_transparent public static func /= (lhs: inout UInt, rhs: UInt)
  @_transparent public static func % (lhs: UInt, rhs: UInt) -> UInt
  @_transparent public static func %= (lhs: inout UInt, rhs: UInt)
  @_transparent public static func & (lhs: UInt, rhs: UInt) -> UInt
  @_transparent public static func | (lhs: UInt, rhs: UInt) -> UInt
  @_transparent public static func ^ (lhs: UInt, rhs: UInt) -> UInt
  @_transparent public static func &+ (lhs: UInt, rhs: UInt) -> UInt
  @_transparent public static func &- (lhs: UInt, rhs: UInt) -> UInt
  @_transparent public static func &* (lhs: UInt, rhs: UInt) -> UInt
}

@frozen public struct Int8: FixedWidthInteger, SignedInteger, _ExpressibleByBuiltinIntegerLiteral, Codable, Sendable {
  public typealias IntegerLiteralType = Int8
  public typealias Magnitude = UInt8
  public typealias Stride = Int
  public var _value: Builtin.Int8
  @_transparent public init(_builtinIntegerLiteral x: Builtin.IntLiteral)
  @_transparent public init(_ _value: Builtin.Int8)
  @_transparent public init(integerLiteral value: Int8)
  @inlinable public init<T>(_ source: T) where T: BinaryInteger
  @inlinable public init?<T>(exactly source: T) where T: BinaryInteger
  @inlinable public init(_ source: Double)
  @inlinable public init?(_ description: String)
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
  @_transparent public static var zero: Int8 { get }
  @_transparent public static var isSigned: Bool { get }
  @_transparent public static var bitWidth: Int { get }
  @_transparent public static var max: Int8 { get }
  @_transparent public static var min: Int8 { get }
  public var magnitude: UInt8 { @_transparent get }
  public var description: String { get }
  public var hashValue: Int { @inlinable get }
  @inlinable public func hash(into hasher: inout Hasher)
  @inlinable public func distance(to other: Int8) -> Int
  @inlinable public func advanced(by n: Int) -> Int8
  @_transparent public static func == (lhs: Int8, rhs: Int8) -> Bool
  @_transparent public static func != (lhs: Int8, rhs: Int8) -> Bool
  @_transparent public static func < (lhs: Int8, rhs: Int8) -> Bool
  @_transparent public static func <= (lhs: Int8, rhs: Int8) -> Bool
  @_transparent public static func >= (lhs: Int8, rhs: Int8) -> Bool
  @_transparent public static func > (lhs: Int8, rhs: Int8) -> Bool
  @_transparent public static func + (lhs: Int8, rhs: Int8) -> Int8
  @_transparent public static func += (lhs: inout Int8, rhs: Int8)
  @_transparent public static func - (lhs: Int8, rhs: Int8) -> Int8
  @_transparent public static func -= (lhs: inout Int8, rhs: Int8)
  @_transparent public static func * (lhs: Int8, rhs: Int8) -> Int8
  @_transparent public static func *= (lhs: inout Int8, rhs: Int8)
  @_transparent public static func / (lhs: Int8, rhs: Int8) -> Int8
  @_transparent public static func /= (lhs: inout Int8, rhs: Int8)
  @_transparent public static func % (lhs: Int8, rhs: Int8) -> Int8
  @_transparent public static func %= (lhs: inout Int8, rhs: Int8)
  @_transparent public static func & (lhs: Int8, rhs: Int8) -> Int8
  @_transparent public static func | (lhs: Int8, rhs: Int8) -> Int8
  @_transparent public static func ^ (lhs: Int8, rhs: Int8) -> Int8
  @_transparent public static func &+ (lhs: Int8, rhs: Int8) -> Int8
  @_transparent public static func &- (lhs: Int8, rhs: Int8) -> Int8
  @_transparent public static func &* (lhs: Int8, rhs: Int8) -> Int8
  @_transparent public static prefix func - (operand: Int8) -> Int8
  @_transparent public mutating func negate()
}

@frozen public struct UInt8: FixedWidthInteger, UnsignedInteger, _ExpressibleByBuiltinIntegerLiteral, Codable, Sendable {
  public typealias IntegerLiteralType = UInt8
  public typealias Magnitude = UInt8
  public typealias Stride = Int
  public var _value: Builtin.Int8
  @_transparent public init(_builtinIntegerLiteral x: Builtin.IntLiteral)
  @_transparent public init(_ _value: Builtin.Int8)
  @_transparent public init(integerLiteral value: UInt8)
  @inlinable public init<T>(_ source: T) where T: BinaryInteger
  @inlinable public init?<T>(exactly source: T) where T: BinaryInteger
  @inlinable public init(_ source: Double)
  @inlinable public init?(_ description: String)
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
  @_transparent public static var zero: UInt8 { get }
  @_transparent public static var isSigned: Bool { get }
  @_transparent public static var bitWidth: Int { get }
  @_transparent public static var max: UInt8 { get }
  @_transparent public static var min: UInt8 { get }
  public var magnitude: UInt8 { @_transparent get }
  public var description: String { get }
  public var hashValue: Int { @inlinable get }
  @inlinable public func hash(into hasher: inout Hasher)
  @inlinable public func distance(to other: UInt8) -> Int
  @inlinable public func advanced(by n: Int) -> UInt8
  @_transparent public static func == (lhs: UInt8, rhs: UInt8) -> Bool
  @_transparent public static func != (lhs: UInt8, rhs: UInt8) -> Bool
  @_transparent public static func < (lhs: UInt8, rhs: UInt8) -> Bool
  @_transparent public static func <= (lhs: UInt8, rhs: UInt8) -> Bool
  @_transparent public static func >= (lhs: UInt8, rhs: UInt8) -> Bool
  @_transparent public static func > (lhs: UInt8, rhs: UInt8) -> Bool
  @_transparent public static func + (lhs: UInt8, rhs: UInt8) -> UInt8
  @_transparent public static func += (lhs: inout UInt8, rhs: UInt8)
  @_transparent public static func - (lhs: UInt8, rhs: UInt8) -> UInt8
  @_transparent public static func -= (lhs: inout UInt8, rhs: UInt8)
  @_transparent public static func * (lhs: UInt8, rhs: UInt8) -> UInt8
  @_transparent public static func *= (lhs: inout UInt8, rhs: UInt8)
  @_transparent public static func / (lhs: UInt8, rhs: UInt8) -> UInt8
  @_transparent public static func /= (lhs: inout UInt8, rhs: UInt8)
  @_transparent public static func % (lhs: UInt8, rhs: UInt8) -> UInt8
  @_transparent public static func %= (lhs: inout UInt8, rhs: UInt8)
  @_transparent public static func & (lhs: UInt8, rhs: UInt8) -> UInt8
  @_transparent public static func | (lhs: UInt8, rhs: UInt8) -> UInt8
  @_transparent public static func ^ (lhs: UInt8, rhs: UInt8) -> UInt8
  @_transparent public static func &+ (lhs: UInt8, rhs: UInt8) -> UInt8
  @_transparent public static func &- (lhs: UInt8, rhs: UInt8) -> UInt8
  @_transparent public static func &* (lhs: UInt8, rhs: UInt8) -> UInt8
}

@frozen public struct Int16: FixedWidthInteger, SignedInteger, _ExpressibleByBuiltinIntegerLiteral, Codable, Sendable {
  public typealias IntegerLiteralType = Int16
  public typealias Magnitude = UInt16
  public typealias Stride = Int
  public var _value: Builtin.Int16
  @_transparent public init(_builtinIntegerLiteral x: Builtin.IntLiteral)
  @_transparent public init(_ _value: Builtin.Int16)
  @_transparent public init(integerLiteral value: Int16)
  @inlinable public init<T>(_ source: T) where T: BinaryInteger
  @inlinable public init?<T>(exactly source: T) where T: BinaryInteger
  @inlinable public init(_ source: Double)
  @inlinable public init?(_ description: String)
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
  @_transparent public static var zero: Int16 { get }
  @_transparent public static var isSigned: Bool { get }
  @_transparent public static var bitWidth: Int { get }
  @_transparent public static var max: Int16 { get }
  @_transparent public static var min: Int16 { get }
  public var magnitude: UInt16 { @_transparent get }
  public var description: String { get }
  public var hashValue: Int { @inlinable get }
  @inlinable public func hash(into hasher: inout Hasher)
  @inlinable public func distance(to other: Int16) -> Int
  @inlinable public func advanced(by n: Int) -> Int16
  @_transparent public static func == (lhs: Int16, rhs: Int16) -> Bool
  @_transparent public static func != (lhs: Int16, rhs: Int16) -> Bool
  @_transparent public static func < (lhs: Int16, rhs: Int16) -> Bool
  @_transparent public static func <= (lhs: Int16, rhs: Int16) -> Bool
  @_transparent public static func >= (lhs: Int16, rhs: Int16) -> Bool
  @_transparent public static func > (lhs: Int16, rhs: Int16) -> Bool
  @_transparent public static func + (lhs: Int16, rhs: Int16) -> Int16
  @_transparent public static func += (lhs: inout Int16, rhs: Int16)
  @_transparent public static func - (lhs: Int16, rhs: Int16) -> Int16
  @_transparent public static func -= (lhs: inout Int16, rhs: Int16)
  @_transparent public static func * (lhs: Int16, rhs: Int16) -> Int16
  @_transparent public static func *= (lhs: inout Int16, rhs: Int16)
  @_transparent public static func / (lhs: Int16, rhs: Int16) -> Int16
  @_transparent public static func /= (lhs: inout Int16, rhs: Int16)
  @_transparent public static func % (lhs: Int16, rhs: Int16) -> Int16
  @_transparent public static func %= (lhs: inout Int16, rhs: Int16)
  @_transparent public static func & (lhs: Int16, rhs: Int16) -> Int16
  @_transparent public static func | (lhs: Int16, rhs: Int16) -> Int16
  @_transparent public static func ^ (lhs: Int16, rhs: Int16) -> Int16
  @_transparent public static func &+ (lhs: Int16, rhs: Int16) -> Int16
  @_transparent public static func &- (lhs: Int16, rhs: Int16) -> Int16
  @_transparent public static func &* (lhs: Int16, rhs: Int16) -> Int16
  @_transparent public static prefix func - (operand: Int16) -> Int16
  @_transparent public mutating func negate()
}

@frozen public struct UInt16: FixedWidthInteger, UnsignedInteger, _ExpressibleByBuiltinIntegerLiteral, Codable, Sendable {
  public typealias IntegerLiteralType = UInt16
  public typealias Magnitude = UInt16
  public typealias Stride = Int
  public var _value: Builtin.Int16
  @_transparent public init(_builtinIntegerLiteral x: Builtin.IntLiteral)
  @_transparent public init(_ _value: Builtin.Int16)
  @_transparent public init(integerLiteral value: UInt16)
  @inlinable public init<T>(_ source: T) where T: BinaryInteger
  @inlinable public init?<T>(exactly source: T) where T: BinaryInteger
  @inlinable public init(_ source: Double)
  @inlinable public init?(_ description: String)
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
  @_transparent public static var zero: UInt16 { get }
  @_transparent public static var isSigned: Bool { get }
  @_transparent public static var bitWidth: Int { get }
  @_transparent public static var max: UInt16 { get }
  @_transparent public static var min: UInt16 { get }
  public var magnitude: UInt16 { @_transparent get }
  public var description: String { get }
  public var hashValue: Int { @inlinable get }
  @inlinable public func hash(into hasher: inout Hasher)
  @inlinable public func distance(to other: UInt16) -> Int
  @inlinable public func advanced(by n: Int) -> UInt16
  @_transparent public static func == (lhs: UInt16, rhs: UInt16) -> Bool
  @_transparent public static func != (lhs: UInt16, rhs: UInt16) -> Bool
  @_transparent public static func < (lhs: UInt16, rhs: UInt16) -> Bool
  @_transparent public static func <= (lhs: UInt16, rhs: UInt16) -> Bool
  @_transparent public static func >= (lhs: UInt16, rhs: UInt16) -> Bool
  @_transparent public static func > (lhs: UInt16, rhs: UInt16) -> Bool
  @_transparent public static func + (lhs: UInt16, rhs: UInt16) -> UInt16
  @_transparent public static func += (lhs: inout UInt16, rhs: UInt16)
  @_transparent public static func - (lhs: UInt16, rhs: UInt16) -> UInt16
  @_transparent public static func -= (lhs: inout UInt16, rhs: UInt16)
  @_transparent public static func * (lhs: UInt16, rhs: UInt16) -> UInt16
  @_transparent public static func *= (lhs: inout UInt16, rhs: UInt16)
  @_transparent public static func / (lhs: UInt16, rhs: UInt16) -> UInt16
  @_transparent public static func /= (lhs: inout UInt16, rhs: UInt16)
  @_transparent public static func % (lhs: UInt16, rhs: UInt16) -> UInt16
  @_transparent public static func %= (lhs: inout UInt16, rhs: UInt16)
  @_transparent public static func & (lhs: UInt16, rhs: UInt16) -> UInt16
  @_transparent public static func | (lhs: UInt16, rhs: UInt16) -> UInt16
  @_transparent public static func ^ (lhs: UInt16, rhs: UInt16) -> UInt16
  @_transparent public static func &+ (lhs: UInt16, rhs: UInt16) -> UInt16
  @_transparent public static func &- (lhs: UInt16, rhs: UInt16) -> UInt16
  @_transparent public static func &* (lhs: UInt16, rhs: UInt16) -> UInt16
}

@frozen public struct Int32: FixedWidthInteger, SignedInteger, _ExpressibleByBuiltinIntegerLiteral, Codable, Sendable {
  public typealias IntegerLiteralType = Int32
  public typealias Magnitude = UInt32
  public typealias Stride = Int
  public var _value: Builtin.Int32
  @_transparent public init(_builtinIntegerLiteral x: Builtin.IntLiteral)
  @_transparent public init(_ _value: Builtin.Int32)
  @_transparent public init(integerLiteral value: Int32)
  @inlinable public init<T>(_ source: T) where T: BinaryInteger
  @inlinable public init?<T>(exactly source: T) where T: BinaryInteger
  @inlinable public init(_ source: Double)
  @inlinable public init?(_ description: String)
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
  @_transparent public static var zero: Int32 { get }
  @_transparent public static var isSigned: Bool { get }
  @_transparent public static var bitWidth: Int { get }
  @_transparent public static var max: Int32 { get }
  @_transparent public static var min: Int32 { get }
  public var magnitude: UInt32 { @_transparent get }
  public var description: String { get }
  public var hashValue: Int { @inlinable get }
  @inlinable public func hash(into hasher: inout Hasher)
  @inlinable public func distance(to other: Int32) -> Int
  @inlinable public func advanced(by n: Int) -> Int32
  @_transparent public static func == (lhs: Int32, rhs: Int32) -> Bool
  @_transparent public static func != (lhs: Int32, rhs: Int32) -> Bool
  @_transparent public static func < (lhs: Int32, rhs: Int32) -> Bool
  @_transparent public static func <= (lhs: Int32, rhs: Int32) -> Bool
  @_transparent public static func >= (lhs: Int32, rhs: Int32) -> Bool
  @_transparent public static func > (lhs: Int32, rhs: Int32) -> Bool
  @_transparent public static func + (lhs: Int32, rhs: Int32) -> Int32
  @_transparent public static func += (lhs: inout Int32, rhs: Int32)
  @_transparent public static func - (lhs: Int32, rhs: Int32) -> Int32
  @_transparent public static func -= (lhs: inout Int32, rhs: Int32)
  @_transparent public static func * (lhs: Int32, rhs: Int32) -> Int32
  @_transparent public static func *= (lhs: inout Int32, rhs: Int32)
  @_transparent public static func / (lhs: Int32, rhs: Int32) -> Int32
  @_transparent public static func /= (lhs: inout Int32, rhs: Int32)
  @_transparent public static func % (lhs: Int32, rhs: Int32) -> Int32
  @_transparent public static func %= (lhs: inout Int32, rhs: Int32)
  @_transparent public static func & (lhs: Int32, rhs: Int32) -> Int32
  @_transparent public static func | (lhs: Int32, rhs: Int32) -> Int32
  @_transparent public static func ^ (lhs: Int32, rhs: Int32) -> Int32
  @_transparent public static func &+ (lhs: Int32, rhs: Int32) -> Int32
  @_transparent public static func &- (lhs: Int32, rhs: Int32) -> Int32
  @_transparent public static func &* (lhs: Int32, rhs: Int32) -> Int32
  @_transparent public static prefix func - (operand: Int32) -> Int32
  @_transparent public mutating func negate()
}

@frozen public struct UInt32: FixedWidthInteger, UnsignedInteger, _ExpressibleByBuiltinIntegerLiteral, Codable, Sendable {
  public typealias IntegerLiteralType = UInt32
  public typealias Magnitude = UInt32
  public typealias Stride = Int
  public var _value: Builtin.Int32
  @_transparent public init(_builtinIntegerLiteral x: Builtin.IntLiteral)
  @_transparent public init(_ _value: Builtin.Int32)
  @_transparent public init(integerLiteral value: UInt32)
  @inlinable public init<T>(_ source: T) where T: BinaryInteger
  @inlinable public init?<T>(exactly source: T) where T: BinaryInteger
  @inlinable public init(_ source: Double)
  @inlinable public init?(_ description: String)
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
  @_transparent public static var zero: UInt32 { get }
  @_transparent public static var isSigned: Bool { get }
  @_transparent public static var bitWidth: Int { get }
  @_transparent public static var max: UInt32 { get }
  @_transparent public static var min: UInt32 { get }
  public var magnitude: UInt32 { @_transparent get }
  public var description: String { get }
  public var hashValue: Int { @inlinable get }
  @inlinable public func hash(into hasher: inout Hasher)
  @inlinable public func distance(to other: UInt32) -> Int
  @inlinable public func advanced(by n: Int) -> UInt32
  @_transparent public static func == (lhs: UInt32, rhs: UInt32) -> Bool
  @_transparent public static func != (lhs: UInt32, rhs: UInt32) -> Bool
  @_transparent public static func < (lhs: UInt32, rhs: UInt32) -> Bool
  @_transparent public static func <= (lhs: UInt32, rhs: UInt32) -> Bool
  @_transparent public static func >= (lhs: UInt32, rhs: UInt32) -> Bool
  @_transparent public static func > (lhs: UInt32, rhs: UInt32) -> Bool
  @_transparent public static func + (lhs: UInt32, rhs: UInt32) -> UInt32
  @_transparent public static func += (lhs: inout UInt32, rhs: UInt32)
  @_transparent public static func - (lhs: UInt32, rhs: UInt32) -> UInt32
  @_transparent public static func -= (lhs: inout UInt32, rhs: UInt32)
  @_transparent public static func * (lhs: UInt32, rhs: UInt32) -> UInt32
  @_transparent public static func *= (lhs: inout UInt32, rhs: UInt32)
  @_transparent public static func / (lhs: UInt32, rhs: UInt32) -> UInt32
  @_transparent public static func /= (lhs: inout UInt32, rhs: UInt32)
  @_transparent public static func % (lhs: UInt32, rhs: UInt32) -> UInt32
  @_transparent public static func %= (lhs: inout UInt32, rhs: UInt32)
  @_transparent public static func & (lhs: UInt32, rhs: UInt32) -> UInt32
  @_transparent public static func | (lhs: UInt32, rhs: UInt32) -> UInt32
  @_transparent public static func ^ (lhs: UInt32, rhs: UInt32) -> UInt32
  @_transparent public static func &+ (lhs: UInt32, rhs: UInt32) -> UInt32
  @_transparent public static func &- (lhs: UInt32, rhs: UInt32) -> UInt32
  @_transparent public static func &* (lhs: UInt32, rhs: UInt32) -> UInt32
}

@frozen public struct Int64: FixedWidthInteger, SignedInteger, _ExpressibleByBuiltinIntegerLiteral, Codable, Sendable {
  public typealias IntegerLiteralType = Int64
  public typealias Magnitude = UInt64
  public typealias Stride = Int
  public var _value: Builtin.Int64
  @_transparent public init(_builtinIntegerLiteral x: Builtin.IntLiteral)
  @_transparent public init(_ _value: Builtin.Int64)
  @_transparent public init(integerLiteral value: Int64)
  @inlinable public init<T>(_ source: T) where T: BinaryInteger
  @inlinable public init?<T>(exactly source: T) where T: BinaryInteger
  @inlinable public init(_ source: Double)
  @inlinable public init?(_ description: String)
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
  @_transparent public static var zero: Int64 { get }
  @_transparent public static var isSigned: Bool { get }
  @_transparent public static var bitWidth: Int { get }
  @_transparent public static var max: Int64 { get }
  @_transparent public static var min: Int64 { get }
  public var magnitude: UInt64 { @_transparent get }
  public var description: String { get }
  public var hashValue: Int { @inlinable get }
  @inlinable public func hash(into hasher: inout Hasher)
  @inlinable public func distance(to other: Int64) -> Int
  @inlinable public func advanced(by n: Int) -> Int64
  @_transparent public static func == (lhs: Int64, rhs: Int64) -> Bool
  @_transparent public static func != (lhs: Int64, rhs: Int64) -> Bool
  @_transparent public static func < (lhs: Int64, rhs: Int64) -> Bool
  @_transparent public static func <= (lhs: Int64, rhs: Int64) -> Bool
  @_transparent public static func >= (lhs: Int64, rhs: Int64) -> Bool
  @_transparent public static func > (lhs: Int64, rhs: Int64) -> Bool
  @_transparent public static func + (lhs: Int64, rhs: Int64) -> Int64
  @_transparent public static func += (lhs: inout Int64, rhs: Int64)
  @_transparent public static func - (lhs: Int64, rhs: Int64) -> Int64
  @_transparent public static func -= (lhs: inout Int64, rhs: Int64)
  @_transparent public static func * (lhs: Int64, rhs: Int64) -> Int64
  @_transparent public static func *= (lhs: inout Int64, rhs: Int64)
  @_transparent public static func / (lhs: Int64, rhs: Int64) -> Int64
  @_transparent public static func /= (lhs: inout Int64, rhs: Int64)
  @_transparent public static func % (lhs: Int64, rhs: Int64) -> Int64
  @_transparent public static func %= (lhs: inout Int64, rhs: Int64)
  @_transparent public static func & (lhs: Int64, rhs: Int64) -> Int64
  @_transparent public static func | (lhs: Int64, rhs: Int64) -> Int64
  @_transparent public static func ^ (lhs: Int64, rhs: Int64) -> Int64
  @_transparent public static func &+ (lhs: Int64, rhs: Int64) -> Int64
  @_transparent public static func &- (lhs: Int64, rhs: Int64) -> Int64
  @_transparent public static func &* (lhs: Int64, rhs: Int64) -> Int64
  @_transparent public static prefix func - (operand: Int64) -> Int64
  @_transparent public mutating func negate()
}

@frozen public struct UInt64: FixedWidthInteger, UnsignedInteger, _ExpressibleByBuiltinIntegerLiteral, Codable, Sendable {
  public typealias IntegerLiteralType = UInt64
  public typealias Magnitude = UInt64
  public typealias Stride = Int
  public var _value: Builtin.Int64
  @_transparent public init(_builtinIntegerLiteral x: Builtin.IntLiteral)
  @_transparent public init(_ _value: Builtin.Int64)
  @_transparent public init(integerLiteral value: UInt64)
  @inlinable public init<T>(_ source: T) where T: BinaryInteger
  @inlinable public init?<T>(exactly source: T) where T: BinaryInteger
  @inlinable public init(_ source: Double)
  @inlinable public init?(_ description: String)
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
  @_transparent public static var zero: UInt64 { get }
  @_transparent public static var isSigned: Bool { get }
  @_transparent public static var bitWidth: Int { get }
  @_transparent public static var max: UInt64 { get }
  @_transparent public static var min: UInt64 { get }
  public var magnitude: UInt64 { @_transparent get }
  public var description: String { get }
  public var hashValue: Int { @inlinable get }
  @inlinable public func hash(into hasher: inout Hasher)
  @inlinable public func distance(to other: UInt64) -> Int
  @inlinable public func advanced(by n: Int) -> UInt64
  @_transparent public static func == (lhs: UInt64, rhs: UInt64) -> Bool
  @_transparent public static func != (lhs: UInt64, rhs: UInt64) -> Bool
  @_transparent public static func < (lhs: UInt64, rhs: UInt64) -> Bool
  @_transparent public static func <= (lhs: UInt64, rhs: UInt64) -> Bool
  @_transparent public static func >= (lhs: UInt64, rhs: UInt64) -> Bool
  @_transparent public static func > (lhs: UInt64, rhs: UInt64) -> Bool
  @_transparent public static func + (lhs: UInt64, rhs: UInt64) -> UInt64
  @_transparent public static func += (lhs: inout UInt64, rhs: UInt64)
  @_transparent public static func - (lhs: UInt64, rhs: UInt64) -> UInt64
  @_transparent public static func -= (lhs: inout UInt64, rhs: UInt64)
  @_transparent public static func * (lhs: UInt64, rhs: UInt64) -> UInt64
  @_transparent public static func *= (lhs: inout UInt64, rhs: UInt64)
  @_transparent public static func / (lhs: UInt64, rhs: UInt64) -> UInt64
  @_transparent public static func /= (lhs: inout UInt64, rhs: UInt64)
  @_transparent public static func % (lhs: UInt64, rhs: UInt64) -> UInt64
  @_transparent public static func %= (lhs: inout UInt64, rhs: UInt64)
  @_transparent public static func & (lhs: UInt64, rhs: UInt64) -> UInt64
  @_transparent public static func | (lhs: UInt64, rhs: UInt64) -> UInt64
  @_transparent public static func ^ (lhs: UInt64, rhs: UInt64) -> UInt64
  @_transparent public static func &+ (lhs: UInt64, rhs: UInt64) -> UInt64
  @_transparent public static func &- (lhs: UInt64, rhs: UInt64) -> UInt64
  @_transparent public static func &* (lhs: UInt64, rhs: UInt64) -> UInt64
}

@frozen public struct Int128: FixedWidthInteger, SignedInteger, _ExpressibleByBuiltinIntegerLiteral, Codable, Sendable {
  public typealias IntegerLiteralType = Int128
  public typealias Magnitude = UInt128
  public typealias Stride = Int
  public var _value: Builtin.Int128
  @_transparent public init(_builtinIntegerLiteral x: Builtin.IntLiteral)
  @_transparent public init(_ _value: Builtin.Int128)
  @_transparent public init(integerLiteral value: Int128)
  @inlinable public init<T>(_ source: T) where T: BinaryInteger
  @inlinable public init?<T>(exactly source: T) where T: BinaryInteger
  @inlinable public init(_ source: Double)
  @inlinable public init?(_ description: String)
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
  @_transparent public static var zero: Int128 { get }
  @_transparent public static var isSigned: Bool { get }
  @_transparent public static var bitWidth: Int { get }
  @_transparent public static var max: Int128 { get }
  @_transparent public static var min: Int128 { get }
  public var magnitude: UInt128 { @_transparent get }
  public var description: String { get }
  public var hashValue: Int { @inlinable get }
  @inlinable public func hash(into hasher: inout Hasher)
  @inlinable public func distance(to other: Int128) -> Int
  @inlinable public func advanced(by n: Int) -> Int128
  @_transparent public static func == (lhs: Int128, rhs: Int128) -> Bool
  @_transparent public static func != (lhs: Int128, rhs: Int128) -> Bool
  @_transparent public static func < (lhs: Int128, rhs: Int128) -> Bool
  @_transparent public static func <= (lhs: Int128, rhs: Int128) -> Bool
  @_transparent public static func >= (lhs: Int128, rhs: Int128) -> Bool
  @_transparent public static func > (lhs: Int128, rhs: Int128) -> Bool
  @_transparent public static func + (lhs: Int128, rhs: Int128) -> Int128
  @_transparent public static func += (lhs: inout Int128, rhs: Int128)
  @_transparent public static func - (lhs: Int128, rhs: Int128) -> Int128
  @_transparent public static func -= (lhs: inout Int128, rhs: Int128)
  @_transparent public static func * (lhs: Int128, rhs: Int128) -> Int128
  @_transparent public static func *= (lhs: inout Int128, rhs: Int128)
  @_transparent public static func / (lhs: Int128, rhs: Int128) -> Int128
  @_transparent public static func /= (lhs: inout Int128, rhs: Int128)
  @_transparent public static func % (lhs: Int128, rhs: Int128) -> Int128
  @_transparent public static func %= (lhs: inout Int128, rhs: Int128)
  @_transparent public static func & (lhs: Int128, rhs: Int128) -> Int128
  @_transparent public static func | (lhs: Int128, rhs: Int128) -> Int128
  @_transparent public static func ^ (lhs: Int128, rhs: Int128) -> Int128
  @_transparent public static func &+ (lhs: Int128, rhs: Int128) -> Int128
  @_transparent public static func &- (lhs: Int128, rhs: Int128) -> Int128
  @_transparent public static func &* (lhs: Int128, rhs: Int128) -> Int128
  @_transparent public static prefix func - (operand: Int128) -> Int128
  @_transparent public mutating func negate()
}

@frozen public struct UInt128: FixedWidthInteger, UnsignedInteger, _ExpressibleByBuiltinIntegerLiteral, Codable, Sendable {
  public typealias IntegerLiteralType = UInt128
  public typealias Magnitude = UInt128
  public typealias Stride = Int
  public var _value: Builtin.Int128
  @_transparent public init(_builtinIntegerLiteral x: Builtin.IntLiteral)
  @_transparent public init(_ _value: Builtin.Int128)
  @_transparent public init(integerLiteral value: UInt128)
  @inlinable public init<T>(_ source: T) where T: BinaryInteger
  @inlinable public init?<T>(exactly source: T) where T: BinaryInteger
  @inlinable public init(_ source: Double)
  @inlinable public init?(_ description: String)
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
  @_transparent public static var zero: UInt128 { get }
  @_transparent public static var isSigned: Bool { get }
  @_transparent public static var bitWidth: Int { get }
  @_transparent public static var max: UInt128 { get }
  @_transparent public static var min: UInt128 { get }
  public var magnitude: UInt128 { @_transparent get }
  public var description: String { get }
  public var hashValue: Int { @inlinable get }
  @inlinable public func hash(into hasher: inout Hasher)
  @inlinable public func distance(to other: UInt128) -> Int
  @inlinable public func advanced(by n: Int) -> UInt128
  @_transparent public static func == (lhs: UInt128, rhs: UInt128) -> Bool
  @_transparent public static func != (lhs: UInt128, rhs: UInt128) -> Bool
  @_transparent public static func < (lhs: UInt128, rhs: UInt128) -> Bool
  @_transparent public static func <= (lhs: UInt128, rhs: UInt128) -> Bool
  @_transparent public static func >= (lhs: UInt128, rhs: UInt128) -> Bool
  @_transparent public static func > (lhs: UInt128, rhs: UInt128) -> Bool
  @_transparent public static func + (lhs: UInt128, rhs: UInt128) -> UInt128
  @_transparent public static func += (lhs: inout UInt128, rhs: UInt128)
  @_transparent public static func - (lhs: UInt128, rhs: UInt128) -> UInt128
  @_transparent public static func -= (lhs: inout UInt128, rhs: UInt128)
  @_transparent public static func * (lhs: UInt128, rhs: UInt128) -> UInt128
  @_transparent public static func *= (lhs: inout UInt128, rhs: UInt128)
  @_transparent public static func / (lhs: UInt128, rhs: UInt128) -> UInt128
  @_transparent public static func /= (lhs: inout UInt128, rhs: UInt128)
  @_transparent public static func % (lhs: UInt128, rhs: UInt128) -> UInt128
  @_transparent public static func %= (lhs: inout UInt128, rhs: UInt128)
  @_transparent public static func & (lhs: UInt128, rhs: UInt128) -> UInt128
  @_transparent public static func | (lhs: UInt128, rhs: UInt128) -> UInt128
  @_transparent public static func ^ (lhs: UInt128, rhs: UInt128) -> UInt128
  @_transparent public static func &+ (lhs: UInt128, rhs: UInt128) -> UInt128
  @_transparent public static func &- (lhs: UInt128, rhs: UInt128) -> UInt128
  @_transparent public static func &* (lhs: UInt128, rhs: UInt128) -> UInt128
}

@frozen public struct Double: BinaryFloatingPoint, _ExpressibleByBuiltinFloatLiteral, Codable, Sendable {
  public typealias Magnitude = Double
  public typealias Stride = Double
  public typealias IntegerLiteralType = Int64
  public typealias FloatLiteralType = Double
  public var _value: Builtin.FPIEEE64
  @_transparent public init()
  @_transparent public init(_ _bits: Builtin.FPIEEE64)
  @_transparent public init(_builtinFloatLiteral value: Builtin.FPIEEE64)
  @_transparent public init(floatLiteral value: Double)
  @_transparent public init(integerLiteral value: Int64)
  @_transparent public init(_ v: Int)
  @inlinable public init(_ other: Float)
  @inlinable public init?<Source>(exactly value: Source) where Source: BinaryInteger
  @inlinable public init?<S>(_ text: S) where S: StringProtocol
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
  @_transparent public static var zero: Double { get }
  @inlinable public static var pi: Double { get }
  @inlinable public var magnitude: Double { get }
  public var hashValue: Int { get }
  public func hash(into hasher: inout Hasher)
  public func squareRoot() -> Double
  @_transparent public func distance(to other: Double) -> Double
  @_transparent public func advanced(by amount: Double) -> Double
  @_transparent public mutating func negate()
  @_transparent public static prefix func - (x: Double) -> Double
  @_transparent public static func == (lhs: Double, rhs: Double) -> Bool
  @_transparent public static func < (lhs: Double, rhs: Double) -> Bool
  @_transparent public static func <= (lhs: Double, rhs: Double) -> Bool
  @_transparent public static func > (lhs: Double, rhs: Double) -> Bool
  @_transparent public static func >= (lhs: Double, rhs: Double) -> Bool
  @_transparent public static func + (lhs: Double, rhs: Double) -> Double
  @_transparent public static func += (lhs: inout Double, rhs: Double)
  @_transparent public static func - (lhs: Double, rhs: Double) -> Double
  @_transparent public static func -= (lhs: inout Double, rhs: Double)
  @_transparent public static func * (lhs: Double, rhs: Double) -> Double
  @_transparent public static func *= (lhs: inout Double, rhs: Double)
  @_transparent public static func / (lhs: Double, rhs: Double) -> Double
  @_transparent public static func /= (lhs: inout Double, rhs: Double)
}
extension Double: CustomStringConvertible, CustomDebugStringConvertible {
  public var description: String { get }
  public var debugDescription: String { get }
}

@frozen public struct Float: BinaryFloatingPoint, _ExpressibleByBuiltinFloatLiteral, Codable, Sendable {
  public typealias Magnitude = Float
  public typealias Stride = Float
  public typealias IntegerLiteralType = Int64
  public typealias FloatLiteralType = Float
  public var _value: Builtin.FPIEEE32
  @_transparent public init()
  @_transparent public init(_ _bits: Builtin.FPIEEE32)
  @_transparent public init(_builtinFloatLiteral value: Builtin.FPIEEE64)
  @_transparent public init(floatLiteral value: Float)
  @_transparent public init(integerLiteral value: Int64)
  @_transparent public init(_ v: Int)
  @inlinable public init(_ other: Double)
  @inlinable public init?<Source>(exactly value: Source) where Source: BinaryInteger
  @inlinable public init?<S>(_ text: S) where S: StringProtocol
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
  @_transparent public static var zero: Float { get }
  @inlinable public static var pi: Float { get }
  @inlinable public var magnitude: Float { get }
  public var hashValue: Int { get }
  public func hash(into hasher: inout Hasher)
  public func squareRoot() -> Float
  @_transparent public func distance(to other: Float) -> Float
  @_transparent public func advanced(by amount: Float) -> Float
  @_transparent public mutating func negate()
  @_transparent public static prefix func - (x: Float) -> Float
  @_transparent public static func == (lhs: Float, rhs: Float) -> Bool
  @_transparent public static func < (lhs: Float, rhs: Float) -> Bool
  @_transparent public static func <= (lhs: Float, rhs: Float) -> Bool
  @_transparent public static func > (lhs: Float, rhs: Float) -> Bool
  @_transparent public static func >= (lhs: Float, rhs: Float) -> Bool
  @_transparent public static func + (lhs: Float, rhs: Float) -> Float
  @_transparent public static func += (lhs: inout Float, rhs: Float)
  @_transparent public static func - (lhs: Float, rhs: Float) -> Float
  @_transparent public static func -= (lhs: inout Float, rhs: Float)
  @_transparent public static func * (lhs: Float, rhs: Float) -> Float
  @_transparent public static func *= (lhs: inout Float, rhs: Float)
  @_transparent public static func / (lhs: Float, rhs: Float) -> Float
  @_transparent public static func /= (lhs: inout Float, rhs: Float)
}
extension Float: CustomStringConvertible, CustomDebugStringConvertible {
  public var description: String { get }
  public var debugDescription: String { get }
}

public protocol StringProtocol: BidirectionalCollection, Comparable, ExpressibleByStringInterpolation, Hashable, LosslessStringConvertible, TextOutputStream where Element == Character, Index == String.Index, StringInterpolation == DefaultStringInterpolation, SubSequence: StringProtocol {
  func hasPrefix(_ prefix: String) -> Bool
  func hasSuffix(_ suffix: String) -> Bool
  func lowercased() -> String
  func uppercased() -> String
}
public typealias _CocoaString = AnyObject
@frozen @_addressableForDependencies public struct _StringGuts: @unchecked Sendable {
  internal var _object: _StringObject
}
@frozen internal struct _StringObject {
  internal var _countAndFlagsBits: UInt64
  internal var _object: Builtin.BridgeObject
}
@frozen public struct String {
  public var _guts: _StringGuts
  @inlinable @_semantics("string.init_empty") public init()
  public init<Subject>(describing instance: Subject)
  public init<Subject>(reflecting subject: Subject)
  public init<T>(_ value: T) where T: LosslessStringConvertible
  public init(repeating repeatedValue: String, count: Int)
  public init(_ substring: Substring)
  public init(_ c: Character)
  @frozen public struct Index: Sendable {
    internal var _rawBits: UInt64
  }
  public mutating func append(_ other: String)
  public mutating func append(_ c: Character)
  public mutating func append<S>(contentsOf newElements: S) where S: Sequence, S.Element == Character
  public func hasPrefix(_ prefix: String) -> Bool
  public func hasSuffix(_ suffix: String) -> Bool
  public func lowercased() -> String
  public func uppercased() -> String
  @inlinable public var isEmpty: Bool { get }
  public var count: Int { get }
}
extension String.Index: Equatable, Comparable, Hashable {
  public static func == (lhs: String.Index, rhs: String.Index) -> Bool
  public static func < (lhs: String.Index, rhs: String.Index) -> Bool
  public func hash(into hasher: inout Hasher)
  public var hashValue: Int { get }
}
extension String: Sendable {}
extension String: Equatable, Comparable, Hashable {
  @inlinable public static func == (lhs: String, rhs: String) -> Bool
  @inlinable public static func < (lhs: String, rhs: String) -> Bool
  public func hash(into hasher: inout Hasher)
  public var hashValue: Int { get }
}
extension String: _ExpressibleByBuiltinUnicodeScalarLiteral, _ExpressibleByBuiltinExtendedGraphemeClusterLiteral, _ExpressibleByBuiltinStringLiteral, ExpressibleByStringLiteral {
  public typealias UnicodeScalarLiteralType = String
  public typealias ExtendedGraphemeClusterLiteralType = String
  public typealias StringLiteralType = String
  public init(_builtinUnicodeScalarLiteral value: Builtin.Int32)
  @inlinable public init(_builtinExtendedGraphemeClusterLiteral start: Builtin.RawPointer, utf8CodeUnitCount: Builtin.Word, isASCII: Builtin.Int1)
  @inlinable public init(_builtinStringLiteral start: Builtin.RawPointer, utf8CodeUnitCount: Builtin.Word, isASCII: Builtin.Int1)
  @inlinable public init(stringLiteral value: String)
}
extension String: ExpressibleByStringInterpolation {
  public typealias StringInterpolation = DefaultStringInterpolation
  @inlinable public init(stringInterpolation: DefaultStringInterpolation)
}
extension String: CustomStringConvertible, CustomDebugStringConvertible, LosslessStringConvertible, TextOutputStream, TextOutputStreamable {
  public var description: String { get }
  public var debugDescription: String { get }
  public mutating func write(_ other: String)
  public func write<Target>(to target: inout Target) where Target: TextOutputStream
}
extension String: BidirectionalCollection, RangeReplaceableCollection {
  public typealias Element = Character
  public typealias SubSequence = Substring
  public typealias Indices = DefaultIndices<String>
  @frozen public struct Iterator: IteratorProtocol, Sendable {
    internal var _guts: _StringGuts
    internal var _position: Int
    internal var _end: Int
    public mutating func next() -> Character?
  }
  public __consuming func makeIterator() -> String.Iterator
  public var startIndex: String.Index { get }
  public var endIndex: String.Index { get }
  public func index(after i: String.Index) -> String.Index
  public func index(before i: String.Index) -> String.Index
  public subscript(i: String.Index) -> Character { get }
  public subscript(bounds: Range<String.Index>) -> Substring { get }
  public mutating func replaceSubrange<C>(_ subrange: Range<String.Index>, with newElements: C) where C: Collection, C.Element == Character
}
extension String: StringProtocol {}
extension String: Codable {
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
}
extension String {
  @inlinable public static func + (lhs: String, rhs: String) -> String
  @inlinable public static func += (lhs: inout String, rhs: String)
}
@frozen public struct Substring: Sendable {
  internal var _slice: Slice<String>
  public init()
}
extension Substring: BidirectionalCollection, RangeReplaceableCollection, StringProtocol {
  public typealias Element = Character
  public typealias Index = String.Index
  public typealias SubSequence = Substring
  public typealias Indices = DefaultIndices<Substring>
  public typealias Iterator = IndexingIterator<Substring>
  public typealias UnicodeScalarLiteralType = String
  public typealias ExtendedGraphemeClusterLiteralType = String
  public typealias StringLiteralType = String
  public typealias StringInterpolation = DefaultStringInterpolation
  public init(stringLiteral value: String)
  public init?(_ description: String)
  public var startIndex: String.Index { get }
  public var endIndex: String.Index { get }
  public func index(after i: String.Index) -> String.Index
  public func index(before i: String.Index) -> String.Index
  public subscript(i: String.Index) -> Character { get }
  public subscript(bounds: Range<String.Index>) -> Substring { get }
  public mutating func replaceSubrange<C>(_ subrange: Range<String.Index>, with newElements: C) where C: Collection, C.Element == Character
  public static func == (lhs: Substring, rhs: Substring) -> Bool
  public static func < (lhs: Substring, rhs: Substring) -> Bool
  public func hash(into hasher: inout Hasher)
  public var hashValue: Int { get }
  public var description: String { get }
  public mutating func write(_ other: String)
  public func hasPrefix(_ prefix: String) -> Bool
  public func hasSuffix(_ suffix: String) -> Bool
  public func lowercased() -> String
  public func uppercased() -> String
}
@frozen public struct Character: Sendable {
  internal var _str: String
}
extension Character: _ExpressibleByBuiltinExtendedGraphemeClusterLiteral, ExpressibleByExtendedGraphemeClusterLiteral, CustomStringConvertible {
  public typealias UnicodeScalarLiteralType = Character
  public typealias ExtendedGraphemeClusterLiteralType = Character
  public init(_builtinUnicodeScalarLiteral value: Builtin.Int32)
  @inlinable public init(_builtinExtendedGraphemeClusterLiteral start: Builtin.RawPointer, utf8CodeUnitCount: Builtin.Word, isASCII: Builtin.Int1)
  @inlinable public init(extendedGraphemeClusterLiteral value: Character)
  public var description: String { get }
}
extension Character: Equatable, Comparable, Hashable {
  @inlinable public static func == (lhs: Character, rhs: Character) -> Bool
  @inlinable public static func < (lhs: Character, rhs: Character) -> Bool
  public func hash(into hasher: inout Hasher)
  public var hashValue: Int { get }
}
@frozen public struct StaticString: Sendable {
  internal var _startPtrOrData: Builtin.Word
  internal var _utf8CodeUnitCount: Builtin.Word
  internal var _flags: Builtin.Int8
  @_transparent public init()
}
extension StaticString: _ExpressibleByBuiltinUnicodeScalarLiteral, _ExpressibleByBuiltinExtendedGraphemeClusterLiteral, _ExpressibleByBuiltinStringLiteral, ExpressibleByStringLiteral {
  public typealias UnicodeScalarLiteralType = StaticString
  public typealias ExtendedGraphemeClusterLiteralType = StaticString
  public typealias StringLiteralType = StaticString
  @_transparent public init(_builtinUnicodeScalarLiteral value: Builtin.Int32)
  @_transparent public init(_builtinExtendedGraphemeClusterLiteral start: Builtin.RawPointer, utf8CodeUnitCount: Builtin.Word, isASCII: Builtin.Int1)
  @_transparent public init(_builtinStringLiteral start: Builtin.RawPointer, utf8CodeUnitCount: Builtin.Word, isASCII: Builtin.Int1)
  @_transparent public init(stringLiteral value: StaticString)
}

@frozen public enum Never {}
extension Never: Sendable, BitwiseCopyable {}
extension Never: Error {}
extension Never: Equatable, Comparable, Hashable {
  public static func == (a: Never, b: Never) -> Bool
  public static func < (a: Never, b: Never) -> Bool
  public func hash(into hasher: inout Hasher)
  public var hashValue: Int { get }
}

@frozen public enum Optional<Wrapped>: ~Copyable, ~Escapable where Wrapped: ~Copyable, Wrapped: ~Escapable {
  case none
  case some(Wrapped)
}
extension Optional: Copyable where Wrapped: Copyable, Wrapped: ~Escapable {}
extension Optional: Escapable where Wrapped: Escapable, Wrapped: ~Copyable {}
extension Optional: Sendable where Wrapped: Sendable, Wrapped: ~Copyable, Wrapped: ~Escapable {}
extension Optional {
  @_transparent public init(_ some: consuming Wrapped)
  @_alwaysEmitIntoClient public func map<E, U>(_ transform: (Wrapped) throws(E) -> U) throws(E) -> U? where E: Error
  @_alwaysEmitIntoClient public func flatMap<E, U>(_ transform: (Wrapped) throws(E) -> U?) throws(E) -> U? where E: Error
  @inlinable public var unsafelyUnwrapped: Wrapped { get }
}
extension Optional: ExpressibleByNilLiteral {
  @_transparent public init(nilLiteral: ())
}
extension Optional: Equatable where Wrapped: Equatable {
  @_transparent public static func == (lhs: Wrapped?, rhs: Wrapped?) -> Bool
}
extension Optional: Hashable where Wrapped: Hashable {
  @inlinable public func hash(into hasher: inout Hasher)
  public var hashValue: Int { get }
}
extension Optional {
  @_transparent public static func ~= (lhs: _OptionalNilComparisonType, rhs: borrowing Wrapped?) -> Bool
  @_transparent public static func == (lhs: borrowing Wrapped?, rhs: _OptionalNilComparisonType) -> Bool
  @_transparent public static func != (lhs: borrowing Wrapped?, rhs: _OptionalNilComparisonType) -> Bool
}
extension Optional: Encodable where Wrapped: Encodable {
  public func encode(to encoder: any Encoder) throws
}
extension Optional: Decodable where Wrapped: Decodable {
  public init(from decoder: any Decoder) throws
}
@frozen public struct _OptionalNilComparisonType: ExpressibleByNilLiteral {
  @_transparent public init(nilLiteral: ())
}
@_transparent @_alwaysEmitIntoClient public func ?? <T>(optional: consuming T?, defaultValue: @autoclosure () throws -> T) rethrows -> T where T: ~Copyable
@_transparent @_alwaysEmitIntoClient public func ?? <T>(optional: consuming T?, defaultValue: @autoclosure () throws -> T?) rethrows -> T? where T: ~Copyable

@frozen public enum Result<Success, Failure>: ~Copyable, ~Escapable where Failure: Error, Success: ~Copyable, Success: ~Escapable {
  case success(Success)
  case failure(Failure)
}
extension Result: Copyable where Success: Copyable, Success: ~Escapable {}
extension Result: Escapable where Success: Escapable, Success: ~Copyable {}
extension Result: Sendable where Success: Sendable, Success: ~Copyable, Success: ~Escapable {}
extension Result {
  @inlinable public func map<NewSuccess>(_ transform: (Success) -> NewSuccess) -> Result<NewSuccess, Failure>
  @_alwaysEmitIntoClient public consuming func get() throws(Failure) -> Success
}

public protocol IteratorProtocol<Element> {
  associatedtype Element
  mutating func next() -> Element?
}
public protocol Sequence<Element> {
  associatedtype Element where Element == Iterator.Element
  associatedtype Iterator: IteratorProtocol
  __consuming func makeIterator() -> Iterator
  var underestimatedCount: Int { get }
}
extension Sequence {
  @inlinable public var lazy: LazySequence<Self> { get }
  @inlinable public __consuming func dropFirst(_ count: Int = 1) -> DropFirstSequence<Self>
  @inlinable public __consuming func dropLast(_ count: Int = 1) -> [Self.Element]
  @inlinable public __consuming func prefix(_ length: Int) -> PrefixSequence<Self>
  @inlinable public __consuming func suffix(_ length: Int) -> [Self.Element]
  @inlinable public var underestimatedCount: Int { get }
  @_alwaysEmitIntoClient public func map<T, E>(_ transform: (Self.Element) throws(E) -> T) throws(E) -> [T] where E: Error
  @inlinable public __consuming func filter(_ isIncluded: (Self.Element) throws -> Bool) rethrows -> [Self.Element]
  @inlinable public func forEach(_ body: (Self.Element) throws -> Void) rethrows
  @inlinable public func reduce<Result>(_ initialResult: Result, _ nextPartialResult: (Result, Self.Element) throws -> Result) rethrows -> Result
  @inlinable public func reduce<Result>(into initialResult: __owned Result, _ updateAccumulatingResult: (inout Result, Self.Element) throws -> ()) rethrows -> Result
  @inlinable public func compactMap<ElementOfResult>(_ transform: (Self.Element) throws -> ElementOfResult?) rethrows -> [ElementOfResult]
  @inlinable public func flatMap<SegmentOfResult>(_ transform: (Self.Element) throws -> SegmentOfResult) rethrows -> [SegmentOfResult.Element] where SegmentOfResult: Sequence
  @inlinable public func contains(where predicate: (Self.Element) throws -> Bool) rethrows -> Bool
  @inlinable public func allSatisfy(_ predicate: (Self.Element) throws -> Bool) rethrows -> Bool
  @inlinable public func first(where predicate: (Self.Element) throws -> Bool) rethrows -> Self.Element?
  @inlinable public func sorted(by areInIncreasingOrder: (Self.Element, Self.Element) throws -> Bool) rethrows -> [Self.Element]
  @inlinable public func enumerated() -> EnumeratedSequence<Self>
  @inlinable public __consuming func reversed() -> [Self.Element]
}
extension Sequence where Self.Element: Equatable {
  @inlinable public func contains(_ element: Self.Element) -> Bool
}
extension Sequence where Self.Element: Comparable {
  @inlinable public func sorted() -> [Self.Element]
  @inlinable public func max() -> Self.Element?
  @inlinable public func min() -> Self.Element?
}
extension Sequence where Self.Element == String {
  public func joined(separator: String = "") -> String
}
@frozen public struct EnumeratedSequence<Base> where Base: Sequence {
  internal var _base: Base
}
extension EnumeratedSequence: Sequence {
  @frozen public struct Iterator: IteratorProtocol {
    internal var _base: Base.Iterator
    internal var _count: Int
    public typealias Element = (offset: Int, element: Base.Element)
    @inlinable public mutating func next() -> (offset: Int, element: Base.Element)?
  }
  @inlinable public __consuming func makeIterator() -> EnumeratedSequence<Base>.Iterator
}
public protocol Collection<Element>: Sequence {
  override associatedtype Element
  associatedtype Index: Comparable
  associatedtype Iterator = IndexingIterator<Self>
  associatedtype SubSequence: Collection = Slice<Self> where Element == SubSequence.Element, Index == SubSequence.Index, SubSequence == SubSequence.SubSequence
  associatedtype Indices: Collection = DefaultIndices<Self> where Index == Indices.Element, Indices == Indices.SubSequence
  var startIndex: Index { get }
  var endIndex: Index { get }
  subscript(position: Index) -> Element { get }
  subscript(bounds: Range<Index>) -> SubSequence { get }
  var indices: Indices { get }
  var isEmpty: Bool { get }
  var count: Int { get }
  func index(_ i: Index, offsetBy distance: Int) -> Index
  func distance(from start: Index, to end: Index) -> Int
  func index(after i: Index) -> Index
  func formIndex(after i: inout Index)
}
extension Collection {
  @inlinable @_alwaysEmitIntoClient public func map<T, E>(_ transform: (Self.Element) throws(E) -> T) throws(E) -> [T] where E: Error
  @inlinable public func formIndex(after i: inout Self.Index)
  @inlinable public func index(_ i: Self.Index, offsetBy distance: Int) -> Self.Index
  @inlinable public func distance(from start: Self.Index, to end: Self.Index) -> Int
  @inlinable public var isEmpty: Bool { get }
  @inlinable public var first: Self.Element? { get }
  @inlinable public var count: Int { get }
  @inlinable public __consuming func prefix(_ maxLength: Int) -> Self.SubSequence
  @inlinable public __consuming func dropFirst(_ k: Int = 1) -> Self.SubSequence
}
extension Collection where Self.Iterator == IndexingIterator<Self> {
  @inlinable public __consuming func makeIterator() -> IndexingIterator<Self>
}
extension Collection where Self.SubSequence == Slice<Self> {
  @inlinable public subscript(bounds: Range<Self.Index>) -> Slice<Self> { get }
}
extension Collection where Self.Indices == DefaultIndices<Self> {
  @inlinable public var indices: DefaultIndices<Self> { get }
}
public protocol BidirectionalCollection<Element>: Collection where Indices: BidirectionalCollection, SubSequence: BidirectionalCollection {
  override associatedtype Element
  override associatedtype Index
  override associatedtype SubSequence
  override associatedtype Indices
  func index(before i: Index) -> Index
}
extension BidirectionalCollection {
  @inlinable public var last: Self.Element? { get }
}
public protocol RandomAccessCollection<Element>: BidirectionalCollection where Indices: RandomAccessCollection, SubSequence: RandomAccessCollection {
  override associatedtype Element
  override associatedtype Index
  override associatedtype SubSequence
  override associatedtype Indices
}
public protocol MutableCollection<Element>: Collection where SubSequence: MutableCollection {
  override associatedtype Element
  override associatedtype Index
  override associatedtype SubSequence
  override subscript(position: Index) -> Element { get set }
}
public protocol RangeReplaceableCollection<Element>: Collection where SubSequence: RangeReplaceableCollection {
  override associatedtype SubSequence
  init()
  mutating func replaceSubrange<C>(_ subrange: Range<Index>, with newElements: __owned C) where C: Collection, C.Element == Element
}
extension RangeReplaceableCollection {
  @inlinable public static func += <Other>(lhs: inout Self, rhs: Other) where Other: Sequence, Self.Element == Other.Element
}
@frozen public struct Repeated<Element> {
  public let count: Int
  public let repeatedValue: Element
}
@frozen public struct StrideTo<Element> where Element: Strideable {
  internal let _start: Element
  internal let _end: Element
  internal let _stride: Element.Stride
}
@frozen public struct AnyCollection<Element> {
  @_alwaysEmitIntoClient public func map<T, E>(_ transform: (Element) throws(E) -> T) throws(E) -> [T] where E: Error
}
@frozen public struct DropFirstSequence<Base> where Base: Sequence {}
@frozen public struct PrefixSequence<Base> where Base: Sequence {}
@frozen public struct AnySequence<Element> {
  @inlinable public __consuming func dropFirst(_ count: Int = 1) -> AnySequence<Element>
  @inlinable public __consuming func dropLast(_ count: Int = 1) -> [Element]
  @inlinable public __consuming func prefix(_ length: Int = 1) -> AnySequence<Element>
  @inlinable public __consuming func suffix(_ length: Int) -> [Element]
}
@frozen public struct UnfoldSequence<Element, State>: Sequence, IteratorProtocol {
  @inlinable public mutating func next() -> Element?
}
@inlinable public func sequence<T>(first: T, next: @escaping (T) -> T?) -> UnfoldSequence<T, (T?, Bool)>
public protocol LazySequenceProtocol: Sequence {
  associatedtype Elements: Sequence = Self where Self.Element == Self.Elements.Element
  var elements: Elements { get }
}
extension LazySequenceProtocol {
  @inlinable public func map<U>(_ transform: @escaping (Self.Element) -> U) -> LazyMapSequence<Self.Elements, U>
  @inlinable public __consuming func filter(_ isIncluded: @escaping (Self.Elements.Element) -> Bool) -> LazyFilterSequence<Self.Elements>
}
@frozen public struct LazySequence<Base> where Base: Sequence {
  internal var _base: Base
}
@frozen public struct LazyMapSequence<Base, Element> where Base: Sequence {
  internal var _base: Base
  internal let _transform: (Base.Element) -> Element
}
@frozen public struct LazyFilterSequence<Base> where Base: Sequence {
  internal var _base: Base
  internal let _predicate: (Base.Element) -> Bool
}
@frozen public struct IndexingIterator<Elements> where Elements: Collection {
  internal let _elements: Elements
  internal var _position: Elements.Index
}
extension IndexingIterator: IteratorProtocol, Sequence {
  public typealias Element = Elements.Element
  public typealias Iterator = IndexingIterator<Elements>
  @inlinable public mutating func next() -> Elements.Element?
  @inlinable public __consuming func makeIterator() -> IndexingIterator<Elements>
}
@frozen public struct Slice<Base> where Base: Collection {
  public var _startIndex: Base.Index
  public var _endIndex: Base.Index
  internal var _base: Base
}
extension Slice: Collection {
  public typealias Index = Base.Index
  public typealias Indices = Base.Indices
  public typealias Element = Base.Element
  public typealias SubSequence = Slice<Base>
  public typealias Iterator = IndexingIterator<Slice<Base>>
  @inlinable public var startIndex: Base.Index { get }
  @inlinable public var endIndex: Base.Index { get }
  @inlinable public subscript(index: Base.Index) -> Base.Element { get }
  @inlinable public subscript(bounds: Range<Base.Index>) -> Slice<Base> { get }
  public var indices: Base.Indices { get }
  @inlinable public func index(after i: Base.Index) -> Base.Index
}
extension Slice: BidirectionalCollection where Base: BidirectionalCollection {
  @inlinable public func index(before i: Base.Index) -> Base.Index
}
extension Slice: RandomAccessCollection where Base: RandomAccessCollection {}
@frozen public struct DefaultIndices<Elements> where Elements: Collection {
  internal var _elements: Elements
  internal var _startIndex: Elements.Index
  internal var _endIndex: Elements.Index
}
extension DefaultIndices: Collection {
  public typealias Index = Elements.Index
  public typealias Element = Elements.Index
  public typealias Indices = DefaultIndices<Elements>
  public typealias SubSequence = DefaultIndices<Elements>
  public typealias Iterator = IndexingIterator<DefaultIndices<Elements>>
  @inlinable public var startIndex: Elements.Index { get }
  @inlinable public var endIndex: Elements.Index { get }
  @inlinable public subscript(i: Elements.Index) -> Elements.Index { get }
  @inlinable public subscript(bounds: Range<Elements.Index>) -> DefaultIndices<Elements> { get }
  @inlinable public func index(after i: Elements.Index) -> Elements.Index
  @inlinable public var indices: DefaultIndices<Elements> { get }
}
extension DefaultIndices: BidirectionalCollection where Elements: BidirectionalCollection {
  @inlinable public func index(before i: Elements.Index) -> Elements.Index
}
extension DefaultIndices: RandomAccessCollection where Elements: RandomAccessCollection {}

public protocol RangeExpression<Bound> {
  associatedtype Bound: Comparable
  func contains(_ element: Bound) -> Bool
}
@frozen public struct Range<Bound> where Bound: Comparable {
  public let lowerBound: Bound
  public let upperBound: Bound
  @inlinable public init(uncheckedBounds bounds: (lower: Bound, upper: Bound))
  @inlinable public func contains(_ element: Bound) -> Bool
  @inlinable public var isEmpty: Bool { get }
}
extension Range: Sequence where Bound: Strideable, Bound.Stride: SignedInteger {
  public typealias Element = Bound
  public typealias Iterator = IndexingIterator<Range<Bound>>
}
extension Range: Collection, BidirectionalCollection, RandomAccessCollection where Bound: Strideable, Bound.Stride: SignedInteger {
  public typealias Index = Bound
  public typealias Indices = Range<Bound>
  public typealias SubSequence = Range<Bound>
  @inlinable public var startIndex: Bound { get }
  @inlinable public var endIndex: Bound { get }
  @inlinable public func index(after i: Bound) -> Bound
  @inlinable public func index(before i: Bound) -> Bound
  @inlinable public var indices: Range<Bound> { get }
  @inlinable public subscript(bounds: Range<Bound>) -> Range<Bound> { get }
  @inlinable public subscript(position: Bound) -> Bound { get }
}
extension Range: RangeExpression {}
extension Range: Equatable {
  @inlinable public static func == (lhs: Range<Bound>, rhs: Range<Bound>) -> Bool
}
@frozen public struct ClosedRange<Bound> where Bound: Comparable {
  public let lowerBound: Bound
  public let upperBound: Bound
  @inlinable public init(uncheckedBounds bounds: (lower: Bound, upper: Bound))
  @inlinable public func contains(_ element: Bound) -> Bool
}
extension ClosedRange where Bound: Strideable, Bound.Stride: SignedInteger {
  @frozen public enum Index {
    case pastEnd
    case inRange(Bound)
  }
}
extension ClosedRange.Index: Comparable {
  @inlinable public static func == (lhs: ClosedRange<Bound>.Index, rhs: ClosedRange<Bound>.Index) -> Bool
  @inlinable public static func < (lhs: ClosedRange<Bound>.Index, rhs: ClosedRange<Bound>.Index) -> Bool
}
extension ClosedRange: Sequence where Bound: Strideable, Bound.Stride: SignedInteger {
  public typealias Element = Bound
  public typealias Iterator = IndexingIterator<ClosedRange<Bound>>
}
extension ClosedRange: Collection, BidirectionalCollection, RandomAccessCollection where Bound: Strideable, Bound.Stride: SignedInteger {
  public typealias SubSequence = Slice<ClosedRange<Bound>>
  public typealias Indices = DefaultIndices<ClosedRange<Bound>>
  @inlinable public var startIndex: ClosedRange<Bound>.Index { get }
  @inlinable public var endIndex: ClosedRange<Bound>.Index { get }
  @inlinable public func index(after i: ClosedRange<Bound>.Index) -> ClosedRange<Bound>.Index
  @inlinable public func index(before i: ClosedRange<Bound>.Index) -> ClosedRange<Bound>.Index
  @inlinable public subscript(position: ClosedRange<Bound>.Index) -> Bound { get }
  @inlinable public subscript(bounds: Range<ClosedRange<Bound>.Index>) -> Slice<ClosedRange<Bound>> { get }
}
extension ClosedRange: RangeExpression {}
extension Comparable {
  @_transparent public static func ..< (minimum: Self, maximum: Self) -> Range<Self>
  @_transparent public static func ... (minimum: Self, maximum: Self) -> ClosedRange<Self>
}
extension RangeExpression {
  @inlinable public static func ~= (pattern: Self, value: Self.Bound) -> Bool
}

public protocol _DestructorSafeContainer {}
@frozen @_eagerMove public struct Array<Element>: _DestructorSafeContainer {
  internal var _buffer: _ArrayBuffer<Element>
}
@frozen internal struct _ArrayBuffer<Element> {
  internal var _storage: _BridgeStorage<__ContiguousArrayStorageBase>
}
@frozen internal struct _BridgeStorage<NativeClass> where NativeClass: AnyObject {
  internal var rawValue: Builtin.BridgeObject
}
@_fixed_layout public class __ContiguousArrayStorageBase {
  deinit
}
extension Array: RandomAccessCollection, MutableCollection {
  public typealias Index = Int
  public typealias Indices = Range<Int>
  public typealias Iterator = IndexingIterator<[Element]>
  public typealias SubSequence = ArraySlice<Element>
  @inlinable public var startIndex: Int { get }
  public var endIndex: Int { @inlinable get }
  @_transparent public func index(after i: Int) -> Int
  @_transparent public func index(before i: Int) -> Int
  @inlinable public subscript(index: Int) -> Element { get _modify }
  @inlinable public subscript(bounds: Range<Int>) -> ArraySlice<Element> { get set }
  @inlinable public var count: Int { get }
}
extension Array: ExpressibleByArrayLiteral {
  public typealias ArrayLiteralElement = Element
  @inlinable public init(arrayLiteral elements: Element...)
}
extension Array: RangeReplaceableCollection {
  @inlinable @_semantics("array.init.empty") public init()
  @inlinable public init<S>(_ s: S) where Element == S.Element, S: Sequence
  @inlinable @_semantics("array.init") public init(repeating repeatedValue: Element, count: Int)
  @inlinable public var capacity: Int { get }
  @inlinable @_semantics("array.append_element") public mutating func append(_ newElement: __owned Element)
  @inlinable @_semantics("array.reserve_capacity_for_append") internal mutating func reserveCapacityForAppend(newElementsCount: Int)
  @inlinable @_semantics("array.append_contentsOf") public mutating func append<S>(contentsOf newElements: __owned S) where Element == S.Element, S: Sequence
  @inlinable public mutating func insert(_ newElement: __owned Element, at i: Int)
  @inlinable public mutating func popLast() -> Element?
  @inlinable public mutating func removeLast() -> Element
  @inlinable @discardableResult public mutating func remove(at index: Int) -> Element
  @inlinable public mutating func removeAll(keepingCapacity keepCapacity: Bool = false)
  @inlinable public mutating func reserveCapacity(_ minimumCapacity: Int)
  @inlinable public mutating func replaceSubrange<C>(_ subrange: Range<Int>, with newElements: __owned C) where Element == C.Element, C: Collection
}
extension Array {
  @inlinable public static func + (lhs: [Element], rhs: [Element]) -> [Element]
  @inlinable public static func += (lhs: inout [Element], rhs: [Element])
}
extension Array: Equatable where Element: Equatable {
  @inlinable public static func == (lhs: [Element], rhs: [Element]) -> Bool
}
extension Array: Hashable where Element: Hashable {
  @inlinable public func hash(into hasher: inout Hasher)
  public var hashValue: Int { get }
}
extension Array: @unchecked Sendable where Element: Sendable {}
extension Array: CustomStringConvertible, CustomDebugStringConvertible {
  public var description: String { get }
  public var debugDescription: String { get }
}
extension Array: Encodable where Element: Encodable {
  public func encode(to encoder: any Encoder) throws
}
extension Array: Decodable where Element: Decodable {
  public init(from decoder: any Decoder) throws
}
@frozen public struct ArraySlice<Element>: _DestructorSafeContainer {
  internal var _buffer: _SliceBuffer<Element>
}
@frozen internal struct _SliceBuffer<Element> {
  public let owner: AnyObject
  public let subscriptBaseAddress: UnsafeMutablePointer<Element>
  public var startIndex: Int
  public var endIndexAndFlags: UInt
}
extension ArraySlice: RandomAccessCollection, MutableCollection {
  public typealias Index = Int
  public typealias Indices = Range<Int>
  public typealias Iterator = IndexingIterator<ArraySlice<Element>>
  public typealias SubSequence = ArraySlice<Element>
  @inlinable public var startIndex: Int { get }
  @inlinable public var endIndex: Int { get }
  @_transparent public func index(after i: Int) -> Int
  @_transparent public func index(before i: Int) -> Int
  @inlinable public subscript(index: Int) -> Element { get _modify }
  @inlinable public subscript(bounds: Range<Int>) -> ArraySlice<Element> { get set }
}
extension ArraySlice: RangeReplaceableCollection {
  @inlinable public init()
  @inlinable public mutating func replaceSubrange<C>(_ subrange: Range<Int>, with newElements: __owned C) where Element == C.Element, C: Collection
}

@frozen @_eagerMove public struct Dictionary<Key, Value> where Key: Hashable {
  public typealias Element = (key: Key, value: Value)
  internal var _variant: Dictionary<Key, Value>._Variant
  @frozen internal enum _Variant {
    case native(Builtin.BridgeObject)
  }
  @inlinable public init()
  @inlinable public init(minimumCapacity: Int)
  @inlinable public init<S>(uniqueKeysWithValues keysAndValues: __owned S) where S: Sequence, S.Element == (Key, Value)
}
extension Dictionary: Sequence {
  @frozen public struct Iterator {
    internal var _variant: Builtin.BridgeObject
  }
  @inlinable public __consuming func makeIterator() -> Dictionary<Key, Value>.Iterator
}
extension Dictionary.Iterator: IteratorProtocol {
  public typealias Element = (key: Key, value: Value)
  @inlinable public mutating func next() -> (key: Key, value: Value)?
}
extension Dictionary: Collection {
  @frozen public struct Index {
    internal var _variant: Builtin.BridgeObject
  }
  public typealias SubSequence = Slice<Dictionary<Key, Value>>
  public typealias Indices = DefaultIndices<Dictionary<Key, Value>>
  @inlinable public var startIndex: Dictionary<Key, Value>.Index { get }
  @inlinable public var endIndex: Dictionary<Key, Value>.Index { get }
  @inlinable public func index(after i: Dictionary<Key, Value>.Index) -> Dictionary<Key, Value>.Index
  @inlinable public subscript(position: Dictionary<Key, Value>.Index) -> Dictionary<Key, Value>.Element { get }
  @inlinable public var count: Int { get }
  @inlinable public var isEmpty: Bool { get }
}
extension Dictionary.Index: Equatable, Comparable {
  @inlinable public static func == (lhs: Dictionary<Key, Value>.Index, rhs: Dictionary<Key, Value>.Index) -> Bool
  @inlinable public static func < (lhs: Dictionary<Key, Value>.Index, rhs: Dictionary<Key, Value>.Index) -> Bool
}
extension Dictionary {
  @inlinable public subscript(key: Key) -> Value? { get set _modify }
  @inlinable public subscript(key: Key, default defaultValue: @autoclosure () -> Value) -> Value { get _modify }
  @inlinable public func mapValues<T>(_ transform: (Value) throws -> T) rethrows -> [Key: T]
  @inlinable @discardableResult public mutating func updateValue(_ value: __owned Value, forKey key: Key) -> Value?
  @inlinable @discardableResult public mutating func removeValue(forKey key: Key) -> Value?
  @inlinable public var keys: Dictionary<Key, Value>.Keys { get }
  @inlinable public var values: Dictionary<Key, Value>.Values { get set }
  @frozen public struct Keys: Collection, Equatable {
    public typealias Element = Key
    public typealias Index = Dictionary<Key, Value>.Index
    public typealias SubSequence = Slice<Dictionary<Key, Value>.Keys>
    public typealias Indices = DefaultIndices<Dictionary<Key, Value>.Keys>
    public typealias Iterator = IndexingIterator<Dictionary<Key, Value>.Keys>
    public var _variant: Builtin.BridgeObject
    @inlinable public var startIndex: Dictionary<Key, Value>.Index { get }
    @inlinable public var endIndex: Dictionary<Key, Value>.Index { get }
    @inlinable public func index(after i: Dictionary<Key, Value>.Index) -> Dictionary<Key, Value>.Index
    @inlinable public subscript(position: Dictionary<Key, Value>.Index) -> Key { get }
    @inlinable public static func == (lhs: Dictionary<Key, Value>.Keys, rhs: Dictionary<Key, Value>.Keys) -> Bool
  }
  @frozen public struct Values: Collection {
    public typealias Element = Value
    public typealias Index = Dictionary<Key, Value>.Index
    public typealias SubSequence = Slice<Dictionary<Key, Value>.Values>
    public typealias Indices = DefaultIndices<Dictionary<Key, Value>.Values>
    public typealias Iterator = IndexingIterator<Dictionary<Key, Value>.Values>
    internal var _variant: Builtin.BridgeObject
    @inlinable public var startIndex: Dictionary<Key, Value>.Index { get }
    @inlinable public var endIndex: Dictionary<Key, Value>.Index { get }
    @inlinable public func index(after i: Dictionary<Key, Value>.Index) -> Dictionary<Key, Value>.Index
    @inlinable public subscript(position: Dictionary<Key, Value>.Index) -> Value { get }
  }
}
extension Dictionary: ExpressibleByDictionaryLiteral {
  @inlinable public init(dictionaryLiteral elements: (Key, Value)...)
}
extension Dictionary: Equatable where Value: Equatable {
  @inlinable public static func == (lhs: [Key: Value], rhs: [Key: Value]) -> Bool
}
extension Dictionary: Hashable where Value: Hashable {
  @inlinable public func hash(into hasher: inout Hasher)
  public var hashValue: Int { get }
}
extension Dictionary: @unchecked Sendable where Key: Sendable, Value: Sendable {}
extension Dictionary: Encodable where Key: Encodable, Value: Encodable {
  public func encode(to encoder: any Encoder) throws
}
extension Dictionary: Decodable where Key: Decodable, Value: Decodable {
  public init(from decoder: any Decoder) throws
}

@frozen @_eagerMove public struct Set<Element> where Element: Hashable {
  internal var _variant: Set<Element>._Variant
  @frozen internal struct _Variant {
    internal var object: Builtin.BridgeObject
  }
  @inlinable public init()
  @inlinable public init<Source>(_ sequence: __owned Source) where Element == Source.Element, Source: Sequence
}
extension Set: Sequence {
  @frozen public struct Iterator {
    internal var _variant: Builtin.BridgeObject
  }
  @inlinable public __consuming func makeIterator() -> Set<Element>.Iterator
  @inlinable public func contains(_ member: Element) -> Bool
}
extension Set.Iterator: IteratorProtocol {
  @inlinable public mutating func next() -> Element?
}
extension Set: Collection {
  @frozen public struct Index {
    internal var _variant: Builtin.BridgeObject
  }
  public typealias SubSequence = Slice<Set<Element>>
  public typealias Indices = DefaultIndices<Set<Element>>
  @inlinable public var startIndex: Set<Element>.Index { get }
  @inlinable public var endIndex: Set<Element>.Index { get }
  @inlinable public subscript(position: Set<Element>.Index) -> Element { get }
  @inlinable public func index(after i: Set<Element>.Index) -> Set<Element>.Index
  @inlinable public var count: Int { get }
  @inlinable public var isEmpty: Bool { get }
}
extension Set.Index: Equatable, Comparable {
  @inlinable public static func == (lhs: Set<Element>.Index, rhs: Set<Element>.Index) -> Bool
  @inlinable public static func < (lhs: Set<Element>.Index, rhs: Set<Element>.Index) -> Bool
}
extension Set: ExpressibleByArrayLiteral {
  @inlinable public init(arrayLiteral elements: Element...)
}
extension Set: Equatable, Hashable {
  @inlinable public static func == (lhs: Set<Element>, rhs: Set<Element>) -> Bool
  @inlinable public func hash(into hasher: inout Hasher)
  public var hashValue: Int { get }
}
extension Set {
  @inlinable @discardableResult public mutating func insert(_ newMember: __owned Element) -> (inserted: Bool, memberAfterInsert: Element)
  @inlinable @discardableResult public mutating func remove(_ member: Element) -> Element?
}
extension Set: @unchecked Sendable where Element: Sendable {}

public protocol CVarArg {
  var _cVarArgEncoding: [Int] { get }
}
public protocol CustomReflectable {
  var customMirror: Mirror { get }
}
public struct Mirror {
  public init(reflecting subject: Any)
  public let subjectType: any Any.Type
}
public protocol _Pointer: BitwiseCopyable, CustomDebugStringConvertible, CustomReflectable, Hashable, Strideable {
  associatedtype Pointee: ~Copyable
  var _rawValue: Builtin.RawPointer { get }
  init(_ _rawValue: Builtin.RawPointer)
}
extension _Pointer {
  @_transparent public static func == (lhs: Self, rhs: Self) -> Bool
  @inlinable public static func < (lhs: Self, rhs: Self) -> Bool
  @inlinable public func hash(into hasher: inout Hasher)
  public var hashValue: Int { get }
  public var debugDescription: String { get }
  public var customMirror: Mirror { get }
}
@frozen public struct UnsafePointer<Pointee>: Copyable where Pointee: ~Copyable {
  public let _rawValue: Builtin.RawPointer
  @_transparent public init(_ _rawValue: Builtin.RawPointer)
}
extension UnsafePointer: BitwiseCopyable, CustomDebugStringConvertible, CustomReflectable, Equatable, Hashable, Comparable, Strideable, _Pointer where Pointee: ~Copyable {
  public typealias Stride = Int
  @_transparent public func distance(to end: UnsafePointer<Pointee>) -> Int
  @_transparent public func advanced(by n: Int) -> UnsafePointer<Pointee>
}
extension UnsafePointer {
  @inlinable public var pointee: Pointee { @_transparent unsafeAddress }
  @inlinable public subscript(i: Int) -> Pointee { @_transparent unsafeAddress }
}
@frozen public struct UnsafeMutablePointer<Pointee>: Copyable where Pointee: ~Copyable {
  public let _rawValue: Builtin.RawPointer
  @_transparent public init(_ _rawValue: Builtin.RawPointer)
}
extension UnsafeMutablePointer: BitwiseCopyable, CustomDebugStringConvertible, CustomReflectable, Equatable, Hashable, Comparable, Strideable, _Pointer where Pointee: ~Copyable {
  public typealias Stride = Int
  @_transparent public func distance(to end: UnsafeMutablePointer<Pointee>) -> Int
  @_transparent public func advanced(by n: Int) -> UnsafeMutablePointer<Pointee>
}
extension UnsafeMutablePointer where Pointee: ~Copyable {
  @inlinable public static func allocate(capacity count: Int) -> UnsafeMutablePointer<Pointee>
  @inlinable public func deallocate()
  @inlinable public func initialize(to value: consuming Pointee)
  @inlinable public func move() -> Pointee
}
extension UnsafeMutablePointer {
  @inlinable public var pointee: Pointee { @_transparent unsafeAddress @_transparent nonmutating unsafeMutableAddress }
  @inlinable public subscript(i: Int) -> Pointee { @_transparent unsafeAddress @_transparent nonmutating unsafeMutableAddress }
}
@frozen public struct UnsafeRawPointer: _Pointer, @unchecked Sendable {
  public typealias Pointee = UInt8
  public typealias Stride = Int
  public let _rawValue: Builtin.RawPointer
  @_transparent public init(_ _rawValue: Builtin.RawPointer)
  @_transparent public func distance(to end: UnsafeRawPointer) -> Int
  @_transparent public func advanced(by n: Int) -> UnsafeRawPointer
}
@frozen public struct UnsafeMutableRawPointer: _Pointer, @unchecked Sendable {
  public typealias Pointee = UInt8
  public typealias Stride = Int
  public let _rawValue: Builtin.RawPointer
  @_transparent public init(_ _rawValue: Builtin.RawPointer)
  @_transparent public func distance(to end: UnsafeMutableRawPointer) -> Int
  @_transparent public func advanced(by n: Int) -> UnsafeMutableRawPointer
}
@frozen public struct AutoreleasingUnsafeMutablePointer<Pointee>: _Pointer, @unchecked Sendable {
  public typealias Stride = Int
  public let _rawValue: Builtin.RawPointer
  @_transparent public init(_ _rawValue: Builtin.RawPointer)
  @_transparent public func distance(to end: AutoreleasingUnsafeMutablePointer<Pointee>) -> Int
  @_transparent public func advanced(by n: Int) -> AutoreleasingUnsafeMutablePointer<Pointee>
}
@frozen public struct OpaquePointer: Sendable {
  internal var _rawValue: Builtin.RawPointer
  @_transparent public init(_ v: Builtin.RawPointer)
}
public class _AppendKeyPath {}
public class AnyKeyPath: _AppendKeyPath {
  final internal var _kvcKeyPathStringPtr: UnsafePointer<Int8>?
}
public class PartialKeyPath<Root>: AnyKeyPath {}
public class KeyPath<Root, Value>: PartialKeyPath<Root> {}
public class WritableKeyPath<Root, Value>: KeyPath<Root, Value> {}
public class ReferenceWritableKeyPath<Root, Value>: WritableKeyPath<Root, Value> {}

public protocol _ObjectiveCBridgeable {
  associatedtype _ObjectiveCType: AnyObject
  func _bridgeToObjectiveC() -> _ObjectiveCType
  static func _forceBridgeFromObjectiveC(_ source: _ObjectiveCType, result: inout Self?)
  static func _conditionallyBridgeFromObjectiveC(_ source: _ObjectiveCType, result: inout Self?) -> Bool
  static func _unconditionallyBridgeFromObjectiveC(_ source: _ObjectiveCType?) -> Self
}

// Called by compiled code.
public typealias _ConvertedObject = AnyObject
@inlinable @_semantics("array.uninitialized_intrinsic") public func _allocateUninitializedArray<Element>(_ builtinCount: Builtin.Word) -> (Array<Element>, Builtin.RawPointer)
@_alwaysEmitIntoClient @_semantics("array.finalize_intrinsic") public func _finalizeUninitializedArray<Element>(_ array: __owned Array<Element>) -> Array<Element>
@inlinable @_semantics("array.dealloc_uninitialized") public func _deallocateUninitializedArray<Element>(_ array: __owned Array<Element>)
@inlinable public func _arrayForceCast<SourceElement, TargetElement>(_ source: Array<SourceElement>) -> Array<TargetElement>
@inlinable @_semantics("array.conditional_cast") public func _arrayConditionalCast<SourceElement, TargetElement>(_ source: [SourceElement]) -> [TargetElement]?
@inlinable public func _dictionaryUpCast<DerivedKey, DerivedValue, BaseKey, BaseValue>(_ source: Dictionary<DerivedKey, DerivedValue>) -> Dictionary<BaseKey, BaseValue> where DerivedKey: Hashable, BaseKey: Hashable
@inlinable public func _dictionaryDownCast<BaseKey, BaseValue, DerivedKey, DerivedValue>(_ source: Dictionary<BaseKey, BaseValue>) -> Dictionary<DerivedKey, DerivedValue> where BaseKey: Hashable, DerivedKey: Hashable
@inlinable public func _dictionaryDownCastConditional<BaseKey, BaseValue, DerivedKey, DerivedValue>(_ source: Dictionary<BaseKey, BaseValue>) -> Dictionary<DerivedKey, DerivedValue>? where BaseKey: Hashable, DerivedKey: Hashable
@inlinable public func _setUpCast<DerivedValue, BaseValue>(_ source: Set<DerivedValue>) -> Set<BaseValue> where DerivedValue: Hashable, BaseValue: Hashable
@inlinable public func _setDownCast<BaseValue, DerivedValue>(_ source: Set<BaseValue>) -> Set<DerivedValue> where BaseValue: Hashable, DerivedValue: Hashable
@inlinable public func _setDownCastConditional<BaseValue, DerivedValue>(_ source: Set<BaseValue>) -> Set<DerivedValue>? where BaseValue: Hashable, DerivedValue: Hashable
@inlinable public func _convertToAnyHashable<H>(_ value: H) -> AnyHashable where H: Hashable
@_silgen_name("swift_getAtKeyPath")
public func _getAtKeyPath<Root, Value>(root: Root, keyPath: KeyPath<Root, Value>) -> Value
@_silgen_name("swift_getAtPartialKeyPath")
public func _getAtPartialKeyPath<Root>(root: Root, keyPath: PartialKeyPath<Root>) -> Any
@_silgen_name("swift_getAtAnyKeyPath")
public func _getAtAnyKeyPath<RootValue>(root: RootValue, keyPath: AnyKeyPath) -> Any?
@_silgen_name("swift_setAtWritableKeyPath")
public func _setAtWritableKeyPath<Root, Value>(root: inout Root, keyPath: WritableKeyPath<Root, Value>, value: __owned Value)
@_silgen_name("swift_setAtReferenceWritableKeyPath")
public func _setAtReferenceWritableKeyPath<Root, Value>(root: Root, keyPath: ReferenceWritableKeyPath<Root, Value>, value: __owned Value)
@_silgen_name("_swift_modifyAtWritableKeyPath_impl")
public func _modifyAtWritableKeyPath_impl<Root, Value>(root: inout Root, keyPath: WritableKeyPath<Root, Value>) -> (UnsafeMutablePointer<Value>, AnyObject?)
@_silgen_name("_swift_modifyAtReferenceWritableKeyPath_impl")
public func _modifyAtReferenceWritableKeyPath_impl<Root, Value>(root: Root, keyPath: ReferenceWritableKeyPath<Root, Value>) -> (UnsafeMutablePointer<Value>, AnyObject?)
@_transparent public func _diagnoseUnexpectedNilOptional(_filenameStart: Builtin.RawPointer, _filenameLength: Builtin.Word, _filenameIsASCII: Builtin.Int1, _line: Builtin.Word, _isImplicitUnwrap: Builtin.Int1)
public func _unexpectedError(_ error: __owned any Error, filenameStart: Builtin.RawPointer, filenameLength: Builtin.Word, filenameIsASCII: Builtin.Int1, line: Builtin.Word)
@_alwaysEmitIntoClient @inlinable public func _unexpectedErrorTyped<E>(_ error: __owned E, filenameStart: Builtin.RawPointer, filenameLength: Builtin.Word, filenameIsASCII: Builtin.Int1, line: Builtin.Word) where E: Error
@_alwaysEmitIntoClient @inlinable public func _willThrowTyped<E>(_ error: E) where E: Error
public func _errorInMain(_ error: any Error)
@_alwaysEmitIntoClient public func _errorInMainTyped<Failure>(_ error: Failure) -> Never where Failure: Error
@_transparent public func _unimplementedInitializer(className: StaticString, initName: StaticString = #function, file: StaticString = #file, line: UInt = #line, column: UInt = #column) -> Never
@_transparent public func _convertPointerToPointerArgument<FromPointer, ToPointer>(_ from: FromPointer) -> ToPointer where FromPointer: _Pointer, ToPointer: _Pointer
@_transparent public func _convertInOutToPointerArgument<ToPointer>(_ from: Builtin.RawPointer) -> ToPointer where ToPointer: _Pointer
@_transparent public func _convertConstArrayToPointerArgument<FromElement, ToPointer>(_ arr: [FromElement]) -> (_ConvertedObject?, ToPointer) where ToPointer: _Pointer
@_transparent public func _convertMutableArrayToPointerArgument<FromElement, ToPointer>(_ a: inout [FromElement]) -> (_ConvertedObject?, ToPointer) where ToPointer: _Pointer
@_transparent public func _convertConstStringToUTF8PointerArgument<ToPointer>(_ str: String) -> (_ConvertedObject?, ToPointer) where ToPointer: _Pointer
@inlinable public func _bridgeAnythingToObjectiveC<T>(_ x: T) -> AnyObject
public func _bridgeAnyObjectToAny(_ possiblyNullObject: AnyObject?) -> Any
public func _getErrorEmbeddedNSError<T>(_ x: T) -> AnyObject? where T: Error
@_transparent public func _stdlib_isOSVersionAtLeast(_ major: Builtin.Word, _ minor: Builtin.Word, _ patch: Builtin.Word) -> Builtin.Int1

// Called by programs.
public func print(_ items: Any..., separator: String = " ", terminator: String = "\n")
public func print<Target>(_ items: Any..., separator: String = " ", terminator: String = "\n", to output: inout Target) where Target: TextOutputStream
@_transparent public func precondition(_ condition: @autoclosure () -> Bool, _ message: @autoclosure () -> String = String(), file: StaticString = #fileID, line: UInt = #line)
@_transparent public func preconditionFailure(_ message: @autoclosure () -> String = String(), file: StaticString = #fileID, line: UInt = #line) -> Never
@_transparent public func assert(_ condition: @autoclosure () -> Bool, _ message: @autoclosure () -> String = String(), file: StaticString = #fileID, line: UInt = #line)
@_transparent public func fatalError(_ message: @autoclosure () -> String = String(), file: StaticString = #fileID, line: UInt = #line) -> Never
@inlinable public func min<T>(_ x: T, _ y: T) -> T where T: Comparable
@inlinable public func max<T>(_ x: T, _ y: T) -> T where T: Comparable
@inlinable public func abs<T>(_ x: T) -> T where T: Comparable, T: SignedNumeric
@_alwaysEmitIntoClient public func swap<T>(_ a: inout T, _ b: inout T) where T: ~Copyable
@_transparent @_semantics("typechecker.type(of:)") public func type<T, Metatype>(of value: T) -> Metatype
@_transparent @_semantics("typechecker.withoutActuallyEscaping(_:do:)") public func withoutActuallyEscaping<ClosureType, ResultType, Failure>(_ closure: ClosureType, do body: (_ escapingClosure: ClosureType) throws(Failure) -> ResultType) throws(Failure) -> ResultType
@_alwaysEmitIntoClient public func withExtendedLifetime<T, E, Result>(_ x: borrowing T, _ body: () throws(E) -> Result) throws(E) -> Result where E: Error, T: ~Copyable, T: ~Escapable, Result: ~Copyable
@inlinable public func zip<Sequence1, Sequence2>(_ sequence1: Sequence1, _ sequence2: Sequence2) -> Zip2Sequence<Sequence1, Sequence2> where Sequence1: Sequence, Sequence2: Sequence
@frozen public struct Zip2Sequence<Sequence1, Sequence2> where Sequence1: Sequence, Sequence2: Sequence {
  internal let _sequence1: Sequence1
  internal let _sequence2: Sequence2
}
@inlinable public func === (lhs: AnyObject?, rhs: AnyObject?) -> Bool
@inlinable public func !== (lhs: AnyObject?, rhs: AnyObject?) -> Bool
@_transparent public func ~= <T>(a: T, b: T) -> Bool where T: Equatable
@inlinable public func == (lhs: (), rhs: ()) -> Bool

@frozen public struct Unmanaged<Instance> where Instance: AnyObject {
  @usableFromInline internal unowned(unsafe) var _value: Instance
  @usableFromInline @_transparent internal init(_private: Instance)
  @_transparent public static func fromOpaque(@_nonEphemeral _ value: UnsafeRawPointer) -> Unmanaged<Instance>
  @_transparent public func toOpaque() -> UnsafeMutableRawPointer
  @_transparent public static func passRetained(_ value: Instance) -> Unmanaged<Instance>
  @_transparent public static func passUnretained(_ value: Instance) -> Unmanaged<Instance>
  @_transparent public func takeUnretainedValue() -> Instance
  @_transparent public func takeRetainedValue() -> Instance
  @inlinable @_transparent public func _withUnsafeGuaranteedRef<Result>(_ body: (Instance) throws -> Result) rethrows -> Result
  @_transparent public func retain() -> Unmanaged<Instance>
  @_transparent public func release()
  @_transparent public func autorelease() -> Unmanaged<Instance>
}

// module: _Concurrency, in symbols Swift
import Swift
@frozen public struct UnownedSerialExecutor: Sendable {
  internal var executor: Builtin.Executor
  @inlinable public init(_ executor: Builtin.Executor)
}
public protocol Actor: AnyObject, Sendable {
  nonisolated var unownedExecutor: UnownedSerialExecutor { get }
}
public protocol GlobalActor {
  associatedtype ActorType: Actor
  static var shared: ActorType { get }
  static var sharedUnownedExecutor: UnownedSerialExecutor { get }
}
extension GlobalActor {
  public static var sharedUnownedExecutor: UnownedSerialExecutor { get }
}
@globalActor final public actor MainActor: GlobalActor {
  public typealias ActorType = MainActor
  public static let shared: MainActor
  nonisolated final public var unownedExecutor: UnownedSerialExecutor { get }
  nonisolated public static var sharedUnownedExecutor: UnownedSerialExecutor { get }
  public static func run<T>(resultType: T.Type = T.self, body: @MainActor @Sendable () throws -> T) async rethrows -> T where T: Sendable
}
public protocol AsyncIteratorProtocol<Element, Failure> {
  associatedtype Element
  associatedtype Failure: Error = any Error
  mutating func next() async throws -> Element?
  mutating func next(isolation actor: isolated (any Actor)?) async throws(Failure) -> Element?
}
public protocol AsyncSequence<Element, Failure> {
  associatedtype AsyncIterator: AsyncIteratorProtocol
  associatedtype Element where Element == AsyncIterator.Element
  associatedtype Failure = AsyncIterator.Failure where Failure == AsyncIterator.Failure
  __consuming func makeAsyncIterator() -> AsyncIterator
}
@frozen public struct UnsafeContinuation<T, E>: Sendable where E: Error {
  internal let context: Builtin.RawUnsafeContinuation
  @_alwaysEmitIntoClient public func resume(returning value: sending T) where E == Never
  @_alwaysEmitIntoClient public func resume(returning value: sending T)
  @_alwaysEmitIntoClient public func resume(throwing error: consuming E)
}
public struct CheckedContinuation<T, E>: Sendable where E: Error {
  public func resume(returning value: sending T)
  public func resume(throwing error: __owned E)
}
@frozen public struct Task<Success, Failure>: Sendable where Success: Sendable, Failure: Error {
  internal let _task: Builtin.NativeObject
}
extension Task {
  public var value: Success { get async throws }
  public func cancel()
}
extension Task where Success == Never, Failure == Never {
  public static var isCancelled: Bool { get }
  public static func sleep(nanoseconds duration: UInt64) async throws
  public static func yield() async
}
extension Task where Failure == Never {
  @discardableResult @_alwaysEmitIntoClient public init(name: String? = nil, priority: TaskPriority? = nil, @_inheritActorContext @_implicitSelfCapture operation: sending @escaping @isolated(any) () async -> Success)
}
extension Task where Failure == any Error {
  @discardableResult @_alwaysEmitIntoClient public init(name: String? = nil, priority: TaskPriority? = nil, @_inheritActorContext @_implicitSelfCapture operation: sending @escaping @isolated(any) () async throws -> Success)
}
public struct TaskPriority: RawRepresentable, Sendable {
  public typealias RawValue = UInt8
  public var rawValue: UInt8
  public init(rawValue: UInt8)
}
@frozen public struct TaskGroup<ChildTaskResult> where ChildTaskResult: Sendable {
  internal let _group: Builtin.RawPointer
  public mutating func next(isolation: isolated (any Actor)? = #isolation) async -> ChildTaskResult?
}
@_transparent public func _checkExpectedExecutor(_filenameStart: Builtin.RawPointer, _filenameLength: Builtin.Word, _filenameIsASCII: Builtin.Int1, _line: Builtin.Word, _executor: Builtin.Executor)
@_alwaysEmitIntoClient internal func _runTaskForBridgedAsyncMethod(@_inheritActorContext _ body: __owned @escaping @Sendable () async -> Void)
@_alwaysEmitIntoClient internal func _createCheckedContinuation<T>(_ continuation: __owned UnsafeContinuation<T, Never>) -> CheckedContinuation<T, Never>
@_alwaysEmitIntoClient internal func _createCheckedThrowingContinuation<T>(_ continuation: __owned UnsafeContinuation<T, any Error>) -> CheckedContinuation<T, any Error>
@_alwaysEmitIntoClient internal func _resumeCheckedContinuation<T>(_ continuation: CheckedContinuation<T, Never>, _ value: sending T)
@_alwaysEmitIntoClient internal func _resumeCheckedThrowingContinuation<T>(_ continuation: CheckedContinuation<T, any Error>, _ value: sending T)
@_alwaysEmitIntoClient internal func _resumeCheckedThrowingContinuationWithError<T>(_ continuation: CheckedContinuation<T, any Error>, _ error: consuming any Error)
@_alwaysEmitIntoClient internal func _resumeUnsafeContinuation<T>(_ continuation: UnsafeContinuation<T, Never>, _ value: sending T)
@_alwaysEmitIntoClient internal func _resumeUnsafeThrowingContinuation<T>(_ continuation: UnsafeContinuation<T, any Error>, _ value: sending T)
@_alwaysEmitIntoClient internal func _resumeUnsafeThrowingContinuationWithError<T>(_ continuation: UnsafeContinuation<T, any Error>, _ error: consuming any Error)

// module: Distributed
import Swift
import _Concurrency
public protocol DistributedActor: AnyObject, Hashable, Identifiable, Sendable {
  associatedtype ActorSystem: DistributedActorSystem where Self.ID == Self.ActorSystem.ActorID
  associatedtype SerializationRequirement where Self.SerializationRequirement == Self.ActorSystem.SerializationRequirement
  nonisolated var actorSystem: ActorSystem { get }
  nonisolated var unownedExecutor: UnownedSerialExecutor { get }
  static func resolve(id: ID, using system: ActorSystem) throws -> Self
}
public struct RemoteCallTarget {}
public struct RemoteCallArgument<Value> {}
public protocol DistributedTargetInvocationEncoder<SerializationRequirement> {
  associatedtype SerializationRequirement
  mutating func recordArgument<Value>(_ argument: RemoteCallArgument<Value>) throws
  mutating func recordReturnType<R>(_ type: R.Type) throws
}
public protocol DistributedTargetInvocationDecoder<SerializationRequirement> {
  associatedtype SerializationRequirement
  mutating func decodeNextArgument<Argument>() throws -> Argument
}
public protocol DistributedTargetInvocationResultHandler<SerializationRequirement> {
  associatedtype SerializationRequirement
  func onReturn<Success>(value: Success) async throws
}
public protocol DistributedActorSystem<SerializationRequirement>: Sendable {
  associatedtype ActorID: Hashable, Sendable
  associatedtype InvocationEncoder: DistributedTargetInvocationEncoder
  associatedtype InvocationDecoder: DistributedTargetInvocationDecoder
  associatedtype ResultHandler: DistributedTargetInvocationResultHandler
  associatedtype SerializationRequirement
  func remoteCall<A, E, R>(on actor: A, target: RemoteCallTarget, invocation: inout InvocationEncoder, throwing: E.Type, returning: R.Type) async throws -> R where A: DistributedActor, A.ID == ActorID, E: Error
  func remoteCallVoid<A, E>(on actor: A, target: RemoteCallTarget, invocation: inout InvocationEncoder, throwing: E.Type) async throws where A: DistributedActor, A.ID == ActorID, E: Error
  func invokeHandlerOnReturn(handler: ResultHandler, resultBuffer: UnsafeRawPointer, metatype: Any.Type) async throws
}

// module: _StringProcessing
import Swift
public struct Regex<Output> {
  @usableFromInline internal init(_regexString pattern: String)
  @usableFromInline internal init(_regexString pattern: String, version: Int)
  public init(_ pattern: String) throws where Output == Substring
}

// module: ObjectiveC
import Swift
@objc public protocol NSObjectProtocol {
  @objc func isEqual(_ object: Any?) -> Bool
  @objc var hash: Int { get }
  @objc var description: String { get }
}
@objc open class NSObject: NSObjectProtocol {
  @objc dynamic public init()
  @objc dynamic open func isEqual(_ object: Any?) -> Bool
  @objc dynamic open var hash: Int { get }
  @objc dynamic open var description: String { get }
}
@frozen public struct NSZone {
  internal var pointer: OpaquePointer
}
extension NSObject: Equatable, Hashable {
  public static func == (lhs: NSObject, rhs: NSObject) -> Bool
  @nonobjc public func hash(into hasher: inout Hasher)
  @nonobjc public var hashValue: Int { get }
}
@frozen public struct Selector: ExpressibleByStringLiteral {
  internal var ptr: OpaquePointer
  public init(_ str: String)
  public init(stringLiteral value: String)
}
@frozen public struct ObjCBool: ExpressibleByBooleanLiteral, Sendable {
  internal var _value: Bool
  public init(_ value: Bool)
  public init(booleanLiteral value: Bool)
  public var boolValue: Bool { get }
}
@_transparent public func _convertBoolToObjCBool(_ x: Bool) -> ObjCBool
@_transparent public func _convertObjCBoolToBool(_ x: ObjCBool) -> Bool

// module: CoreFoundation
import Swift
public protocol _CFObject: AnyObject, Hashable {}
@frozen public struct CGFloat: Sendable {
  public typealias NativeType = Double
  public var native: Double
  @_transparent public init()
  @_transparent public init(_ value: Double)
  @_transparent public init(_ value: Int)
  @_transparent public static func + (lhs: CGFloat, rhs: CGFloat) -> CGFloat
  @_transparent public static func - (lhs: CGFloat, rhs: CGFloat) -> CGFloat
  @_transparent public static func * (lhs: CGFloat, rhs: CGFloat) -> CGFloat
  @_transparent public static func / (lhs: CGFloat, rhs: CGFloat) -> CGFloat
}
extension CGFloat: ExpressibleByIntegerLiteral, ExpressibleByFloatLiteral {
  @_transparent public init(integerLiteral value: Int64)
  @_transparent public init(floatLiteral value: Double)
}
extension CGFloat: Equatable, Comparable, Hashable {
  @_transparent public static func == (lhs: CGFloat, rhs: CGFloat) -> Bool
  @_transparent public static func < (lhs: CGFloat, rhs: CGFloat) -> Bool
  @_transparent public func hash(into hasher: inout Hasher)
  public var hashValue: Int { get }
}
extension Double {
  @_transparent public init(_ value: CGFloat)
}

// module: Foundation
import Swift
@_exported import ObjectiveC
@_exported import CoreFoundation
@objc open class NSError: NSObject {
  @objc public init(domain: String, code: Int, userInfo dict: [String: Any]? = nil)
  @objc open var domain: String { get }
  @objc open var code: Int { get }
}
extension NSError: Error {}
public protocol CustomNSError: Error {
  static var errorDomain: String { get }
}
public protocol LocalizedError: Error {
  var errorDescription: String? { get }
}
extension LocalizedError {
  public var errorDescription: String? { get }
}
public protocol _ObjectiveCBridgeableError: Error {
  init?(_bridgedNSError: NSError)
}
public protocol _ErrorCodeProtocol: Equatable {
  associatedtype _ErrorType: _BridgedStoredNSError where _ErrorType.Code == Self
}
public protocol _BridgedStoredNSError: CustomNSError, _ObjectiveCBridgeableError, Hashable {
  associatedtype Code: _ErrorCodeProtocol, RawRepresentable where Code.RawValue: FixedWidthInteger
  var _nsError: NSError { get }
  init(_nsError error: NSError)
}
public func _convertErrorToNSError(_ error: any Error) -> NSError
public func _convertNSErrorToError(_ error: NSError?) -> any Error
public typealias TimeInterval = Double
public struct Date: Comparable, Hashable, Sendable, Codable {
  public init()
  public init(timeIntervalSince1970: TimeInterval)
  public var timeIntervalSince1970: TimeInterval { get }
  public func timeIntervalSince(_ date: Date) -> TimeInterval
  public static func == (lhs: Date, rhs: Date) -> Bool
  public static func < (lhs: Date, rhs: Date) -> Bool
  public func hash(into hasher: inout Hasher)
  public var hashValue: Int { get }
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
}
@frozen public struct Data: Equatable, Hashable, Sendable, Codable {
  internal var _low: UInt64
  internal var _high: UInt64
  public init()
  public var count: Int { get }
  public static func == (d1: Data, d2: Data) -> Bool
  public func hash(into hasher: inout Hasher)
  public var hashValue: Int { get }
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
}
public struct UUID: Hashable, Equatable, Sendable, Codable {
  public init()
  public init?(uuidString string: String)
  public var uuidString: String { get }
  public static func == (lhs: UUID, rhs: UUID) -> Bool
  public func hash(into hasher: inout Hasher)
  public var hashValue: Int { get }
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
}
public struct URL: Equatable, Hashable, Sendable, Codable {
  public init?(string: String)
  public var absoluteString: String { get }
  public static func == (lhs: URL, rhs: URL) -> Bool
  public func hash(into hasher: inout Hasher)
  public var hashValue: Int { get }
  public init(from decoder: any Decoder) throws
  public func encode(to encoder: any Encoder) throws
}
extension String {
  public init(format: String, _ arguments: any CVarArg...)
}
