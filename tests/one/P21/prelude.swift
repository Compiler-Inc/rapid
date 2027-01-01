// The part of the standard library that the examples of this folder name.
// module: Swift
public typealias AnyObject = Builtin.AnyObject
public typealias Void = ()
public protocol Copyable {}
public protocol Escapable {}
@_marker public protocol Sendable {}
@_marker public protocol BitwiseCopyable {}
@frozen public enum Never {}
@frozen public enum Optional<Wrapped> { case none; case some(Wrapped) }
public protocol _ExpressibleByBuiltinIntegerLiteral { init(_builtinIntegerLiteral value: Builtin.IntLiteral) }
public protocol _ExpressibleByBuiltinFloatLiteral { init(_builtinFloatLiteral value: Builtin.FPIEEE64) }
public protocol _ExpressibleByBuiltinBooleanLiteral { init(_builtinBooleanLiteral value: Builtin.Int1) }
public protocol _ExpressibleByBuiltinUnicodeScalarLiteral { init(_builtinUnicodeScalarLiteral value: Builtin.Int32) }
public protocol _ExpressibleByBuiltinExtendedGraphemeClusterLiteral {
    init(_builtinExtendedGraphemeClusterLiteral start: Builtin.RawPointer, utf8CodeUnitCount: Builtin.Word, isASCII: Builtin.Int1)
}
public protocol _ExpressibleByBuiltinStringLiteral {
    init(_builtinStringLiteral start: Builtin.RawPointer, utf8CodeUnitCount: Builtin.Word, isASCII: Builtin.Int1)
}
public protocol ExpressibleByIntegerLiteral { associatedtype IntegerLiteralType: _ExpressibleByBuiltinIntegerLiteral; init(integerLiteral value: IntegerLiteralType) }
public protocol ExpressibleByFloatLiteral { associatedtype FloatLiteralType; init(floatLiteral value: FloatLiteralType) }
public protocol ExpressibleByBooleanLiteral { associatedtype BooleanLiteralType; init(booleanLiteral value: BooleanLiteralType) }
public protocol ExpressibleByStringLiteral { associatedtype StringLiteralType; init(stringLiteral value: StringLiteralType) }
public protocol ExpressibleByUnicodeScalarLiteral {
    associatedtype UnicodeScalarLiteralType
    init(unicodeScalarLiteral value: UnicodeScalarLiteralType)
}
public protocol ExpressibleByExtendedGraphemeClusterLiteral {
    associatedtype ExtendedGraphemeClusterLiteralType
    init(extendedGraphemeClusterLiteral value: ExtendedGraphemeClusterLiteralType)
}
public protocol ExpressibleByNilLiteral { init(nilLiteral: ()) }
public protocol ExpressibleByArrayLiteral { associatedtype ArrayLiteralElement; init(arrayLiteral elements: ArrayLiteralElement...) }
public protocol ExpressibleByDictionaryLiteral {
    associatedtype Key
    associatedtype Value
    init(dictionaryLiteral elements: (Key, Value)...)
}
@frozen public struct Int {
    @usableFromInline var _value: Builtin.Int64
    public init(_builtinIntegerLiteral value: Builtin.IntLiteral)
    public typealias IntegerLiteralType = Int
    public init(integerLiteral value: Int)
}
extension Int: _ExpressibleByBuiltinIntegerLiteral, ExpressibleByIntegerLiteral {}
@frozen public struct Int8 {
    @usableFromInline var _value: Builtin.Int8
    public init(_builtinIntegerLiteral value: Builtin.IntLiteral)
    public typealias IntegerLiteralType = Int8
    public init(integerLiteral value: Int8)
}
extension Int8: _ExpressibleByBuiltinIntegerLiteral, ExpressibleByIntegerLiteral {}
@frozen public struct UInt64 {
    @usableFromInline var _value: Builtin.Int64
    public init(_builtinIntegerLiteral value: Builtin.IntLiteral)
    public typealias IntegerLiteralType = UInt64
    public init(integerLiteral value: UInt64)
}
extension UInt64: _ExpressibleByBuiltinIntegerLiteral, ExpressibleByIntegerLiteral {}
@frozen public struct Bool {
    @usableFromInline var _value: Builtin.Int1
    public init(_builtinBooleanLiteral value: Builtin.Int1)
    public typealias BooleanLiteralType = Bool
    public init(booleanLiteral value: Bool)
}
extension Bool: _ExpressibleByBuiltinBooleanLiteral, ExpressibleByBooleanLiteral {}
@frozen public struct Double {
    @usableFromInline var _value: Builtin.FPIEEE64
    public init(_builtinIntegerLiteral value: Builtin.IntLiteral)
    public init(_builtinFloatLiteral value: Builtin.FPIEEE64)
    public typealias IntegerLiteralType = Int
    public typealias FloatLiteralType = Double
    public init(integerLiteral value: Int)
    public init(floatLiteral value: Double)
}
extension Double: _ExpressibleByBuiltinIntegerLiteral, _ExpressibleByBuiltinFloatLiteral, ExpressibleByIntegerLiteral, ExpressibleByFloatLiteral {}
@frozen public struct Float {
    @usableFromInline var _value: Builtin.FPIEEE32
    public init(_builtinFloatLiteral value: Builtin.FPIEEE64)
    public typealias FloatLiteralType = Float
    public init(floatLiteral value: Float)
}
extension Float: _ExpressibleByBuiltinFloatLiteral, ExpressibleByFloatLiteral {}
@frozen public struct String {
    var _count: Builtin.Int64
    var _object: Builtin.BridgeObject
    public init(_builtinStringLiteral start: Builtin.RawPointer, utf8CodeUnitCount: Builtin.Word, isASCII: Builtin.Int1)
    public init(_builtinExtendedGraphemeClusterLiteral start: Builtin.RawPointer, utf8CodeUnitCount: Builtin.Word,
                isASCII: Builtin.Int1)
    public init(_builtinUnicodeScalarLiteral value: Builtin.Int32)
    public typealias StringLiteralType = String
    public init(stringLiteral value: String)
    public static func == (lhs: String, rhs: String) -> Bool
    public var hashValue: Int { get }
}
extension String: _ExpressibleByBuiltinStringLiteral {}
extension String: _ExpressibleByBuiltinExtendedGraphemeClusterLiteral {}
extension String: _ExpressibleByBuiltinUnicodeScalarLiteral {}
extension String: ExpressibleByStringLiteral {}
extension String: Hashable {}
@frozen public struct Substring { var _base: String }
@frozen public struct Character {
    var _str: String
    public init(_builtinExtendedGraphemeClusterLiteral start: Builtin.RawPointer, utf8CodeUnitCount: Builtin.Word,
                isASCII: Builtin.Int1)
}
extension Character: _ExpressibleByBuiltinExtendedGraphemeClusterLiteral {}
extension Character: ExpressibleByExtendedGraphemeClusterLiteral {
    public typealias ExtendedGraphemeClusterLiteralType = Character
    public init(extendedGraphemeClusterLiteral value: Character)
}
@frozen public struct Scalar {
    var _value: Builtin.Int32
    public init(_builtinUnicodeScalarLiteral value: Builtin.Int32)
}
extension Scalar: _ExpressibleByBuiltinUnicodeScalarLiteral {}
extension Scalar: ExpressibleByUnicodeScalarLiteral {
    public typealias UnicodeScalarLiteralType = Scalar
    public init(unicodeScalarLiteral value: Scalar)
}
public protocol Error: Sendable {}
public protocol Equatable { static func == (lhs: Self, rhs: Self) -> Bool }
public protocol Hashable: Equatable { var hashValue: Int { get } }
extension Int: Hashable {
    public static func == (lhs: Int, rhs: Int) -> Bool
    public var hashValue: Int { get }
}
@frozen public struct AnyHashable { var _box: any Equatable }
extension AnyHashable: Hashable {
    public static func == (lhs: AnyHashable, rhs: AnyHashable) -> Bool
    public var hashValue: Int { get }
}
@frozen public struct Array<Element> {
    var _buffer: Builtin.BridgeObject
    public typealias ArrayLiteralElement = Element
    public init(arrayLiteral elements: Element...)
}
extension Array: ExpressibleByArrayLiteral {}
@frozen public struct Dictionary<Key: Hashable, Value> {
    var _variant: Builtin.BridgeObject
    public init(dictionaryLiteral elements: (Key, Value)...)
}
extension Dictionary: ExpressibleByDictionaryLiteral {}
@frozen public struct Set<Element: Hashable> {
    var _variant: Builtin.BridgeObject
    public typealias ArrayLiteralElement = Element
    public init(arrayLiteral elements: Element...)
}
extension Set: ExpressibleByArrayLiteral {}
public func _allocateUninitializedArray<Element>(_ count: Builtin.Word) -> (Array<Element>, Builtin.RawPointer)
public func _finalizeUninitializedArray<Element>(_ array: __owned Array<Element>) -> Array<Element>
public func _deallocateUninitializedArray<Element>(_ array: __owned Array<Element>)
public func _arrayForceCast<SourceElement, TargetElement>(_ source: Array<SourceElement>) -> Array<TargetElement>
public func _arrayConditionalCast<SourceElement, TargetElement>(_ source: Array<SourceElement>) -> Array<TargetElement>?
public func _dictionaryUpCast<DerivedKey: Hashable, DerivedValue, BaseKey: Hashable, BaseValue>(
    _ source: Dictionary<DerivedKey, DerivedValue>) -> Dictionary<BaseKey, BaseValue>
public func _dictionaryDownCast<BaseKey: Hashable, BaseValue, DerivedKey: Hashable, DerivedValue>(
    _ source: Dictionary<BaseKey, BaseValue>) -> Dictionary<DerivedKey, DerivedValue>
public func _dictionaryDownCastConditional<BaseKey: Hashable, BaseValue, DerivedKey: Hashable, DerivedValue>(
    _ source: Dictionary<BaseKey, BaseValue>) -> Dictionary<DerivedKey, DerivedValue>?
public func _setUpCast<DerivedValue: Hashable, BaseValue: Hashable>(_ source: Set<DerivedValue>) -> Set<BaseValue>
public func _setDownCast<BaseValue: Hashable, DerivedValue: Hashable>(_ source: Set<BaseValue>) -> Set<DerivedValue>
public func _setDownCastConditional<BaseValue: Hashable, DerivedValue: Hashable>(_ source: Set<BaseValue>) -> Set<DerivedValue>?
public func _convertToAnyHashable<H: Hashable>(_ value: H) -> AnyHashable
public func _diagnoseUnexpectedNilOptional(_filenameStart: Builtin.RawPointer, _filenameLength: Builtin.Word,
    _filenameIsASCII: Builtin.Int1, _line: Builtin.Word, _isImplicitUnwrap: Builtin.Int1)
// module: CoreFoundation
import Swift
@_originallyDefinedIn(module: "CoreGraphics", iOS 17.0) @frozen public struct CGFloat {
    public var native: Double
    public typealias FloatLiteralType = Double
    public init(floatLiteral value: Double)
    public init(_ value: Double)
}
extension CGFloat: ExpressibleByFloatLiteral {}
extension Double {
    @_originallyDefinedIn(module: "CoreGraphics", iOS 17.0) public init(_ value: CGFloat)
}
// module: _StringProcessing
import Swift
public struct Regex<Output> {
    var _first: Any
    public init(_regexString pattern: String, version: Int)
}
