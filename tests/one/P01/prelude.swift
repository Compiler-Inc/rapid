// The part of the standard library that the examples of this folder name. For anything else: tests/one/prelude.swift.
// module: Swift
@frozen public enum Never {}
@frozen public struct Int {
    public init(_builtinIntegerLiteral value: Builtin.IntLiteral)
    public static func + (lhs: Int, rhs: Int) -> Int
    public static func > (lhs: Int, rhs: Int) -> Bool
    @usableFromInline var _value: Builtin.Int64
}
@frozen public struct Bool { @usableFromInline var _value: Builtin.Int1 }
@frozen public struct Double {
    public init(_builtinIntegerLiteral value: Builtin.IntLiteral)
    public static func * (lhs: Double, rhs: Double) -> Double
    public static func / (lhs: Double, rhs: Double) -> Double
    @usableFromInline var _value: Builtin.FPIEEE64
}
@frozen public struct String {
    public init(_builtinStringLiteral start: Builtin.RawPointer, utf8CodeUnitCount: Builtin.Word, isASCII: Builtin.Int1)
    var _object: Builtin.BridgeObject
    var _count: Builtin.Int64
}
@frozen public struct Array<Element> { var _storage: Builtin.BridgeObject }
@frozen public enum Optional<Wrapped> { case none; case some(Wrapped) }
public protocol Error {}
public protocol Equatable { static func == (lhs: Self, rhs: Self) -> Bool }
public protocol ExpressibleByIntegerLiteral { associatedtype IntegerLiteralType }
public protocol ExpressibleByStringLiteral { associatedtype StringLiteralType }
public protocol ExpressibleByArrayLiteral { associatedtype ArrayLiteralElement }
extension Int: ExpressibleByIntegerLiteral { public typealias IntegerLiteralType = Int }
extension Double: ExpressibleByIntegerLiteral { public typealias IntegerLiteralType = Double }
extension String: ExpressibleByStringLiteral { public typealias StringLiteralType = String }
extension Array: ExpressibleByArrayLiteral { public typealias ArrayLiteralElement = Element }
public protocol BinaryInteger {}
extension BinaryInteger { public var description: String { get } }
extension Int: BinaryInteger {}
public protocol Sequence { associatedtype Element }
public protocol Collection: Sequence {}
extension Collection {
    public func map<T, E: Error>(_ transform: (Element) throws(E) -> T) throws(E) -> Array<T>
}
extension Array: Sequence {}
extension Array: Collection {}
public func _allocateUninitializedArray<Element>(_ count: Builtin.Word) -> (Array<Element>, Builtin.RawPointer)
public func _finalizeUninitializedArray<Element>(_ array: __owned Array<Element>) -> Array<Element>
