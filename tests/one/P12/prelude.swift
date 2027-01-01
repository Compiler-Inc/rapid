// module: Swift
// The part of the library that these cases need.
@_marker public protocol Copyable {}
@_marker public protocol Escapable {}
@_marker public protocol Sendable {}
@_marker public protocol BitwiseCopyable {}
public typealias AnyObject = Builtin.AnyObject
public protocol Error: Sendable {}
public protocol Equatable { static func == (a: Self, b: Self) -> Bool }
public protocol Hashable: Equatable { func hash(into hasher: inout Hasher) }
public protocol _ExpressibleByBuiltinIntegerLiteral { init(_builtinIntegerLiteral value: Builtin.IntLiteral) }
public protocol _ExpressibleByBuiltinStringLiteral {
  init(_builtinStringLiteral start: Builtin.RawPointer, utf8CodeUnitCount: Builtin.Word, isASCII: Builtin.Int1)
}
public protocol ExpressibleByStringLiteral { init(stringLiteral value: String) }
@frozen public enum Never {}
@frozen public struct Bool: Sendable {
  public static func && (a: Bool, b: @autoclosure () throws -> Bool) rethrows -> Bool
}
@frozen public struct Int: Hashable, Sendable, _ExpressibleByBuiltinIntegerLiteral {
  public init(_builtinIntegerLiteral value: Builtin.IntLiteral)
  public static func == (a: Int, b: Int) -> Bool
  public static func < (a: Int, b: Int) -> Bool
  public static func + (a: Int, b: Int) -> Int
  public static func += (a: inout Int, b: Int)
  public func hash(into hasher: inout Hasher)
}
@frozen public struct String: Hashable, Sendable, _ExpressibleByBuiltinStringLiteral {
  public init(_builtinStringLiteral start: Builtin.RawPointer, utf8CodeUnitCount: Builtin.Word, isASCII: Builtin.Int1)
  public static func == (a: String, b: String) -> Bool
  public func hash(into hasher: inout Hasher)
}
@frozen public struct Hasher {}
@frozen public enum Optional<Wrapped> { case none, some(Wrapped) }
@frozen public struct AnyHashable {}
@frozen public struct Array<Element> {
  public subscript(index: Int) -> Element { get set }
}
@_semantics("typechecker.type(of:)") public func type<T, Metatype>(of value: T) -> Metatype
@_semantics("typechecker.withoutActuallyEscaping(_:do:)")
public func withoutActuallyEscaping<Function, Result>(_ closure: Function, do body: (Function) throws -> Result) rethrows -> Result
@frozen public struct Dictionary<Key: Hashable, Value> {}
@frozen public struct Set<Element: Hashable> {}
@frozen public struct UnsafePointer<Pointee> {}
@frozen public struct UnsafeMutablePointer<Pointee> {}
@frozen public struct UnsafeRawPointer {}
@frozen public struct UnsafeMutableRawPointer {}
public class AnyKeyPath {}
public class PartialKeyPath<Root>: AnyKeyPath {}
public class KeyPath<Root, Value>: PartialKeyPath<Root> {}
public class WritableKeyPath<Root, Value>: KeyPath<Root, Value> {}
public class ReferenceWritableKeyPath<Root, Value>: WritableKeyPath<Root, Value> {}
// module: _Concurrency
public protocol Actor: AnyObject, Sendable {}
@globalActor public actor MainActor { public static let shared: MainActor }
