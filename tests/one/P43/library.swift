// The part of the standard library that the tests name, and a library with back-deployed functions of every form.
// module: Swift
@frozen public enum Never {}
@frozen public struct Int { @usableFromInline var _value: Builtin.Int64 }
@frozen public struct Bool { @usableFromInline var _value: Builtin.Int1 }
@frozen public struct String {
    var _object: Builtin.BridgeObject
    var _count: Builtin.Int64
}
@_marker public protocol Copyable {}
@_marker public protocol Escapable {}
@_marker public protocol BitwiseCopyable {}
public protocol Error {}
public protocol Equatable { static func == (lhs: Self, rhs: Self) -> Bool }
@_transparent public func _stdlib_isOSVersionAtLeast(_ major: Builtin.Word, _ minor: Builtin.Word, _ patch: Builtin.Word) -> Builtin.Int1
// module: Lib
import Swift
public struct Oops: Error {}
@backDeployed(before: iOS 99.0) public func plain(_ n: Int) -> Int
@backDeployed(before: iOS 26.5) public func early(_ n: Int) -> Int
@backDeployed(before: iOS 99.0) public func nothing()
@backDeployed(before: iOS 99.0) public func whole(_ n: Int) -> Int { return n }
@backDeployed(before: iOS 99.0) public func missing(_ n: Int) -> Int
@backDeployed(before: iOS 99.0) public func never() -> Never
@backDeployed(before: iOS 99.0) public func same<T: Equatable>(_ a: T, _ b: T) -> (T, Bool)
@backDeployed(before: iOS 99.0) public func pair(_ n: Int) -> (Int, String)
@backDeployed(before: iOS 99.0) public func throwing(_ n: Int) throws -> String
@backDeployed(before: iOS 99.0) public func typed(_ n: Int) throws(Oops) -> Int
@backDeployed(before: iOS 99.0) public func later(_ s: String) async -> String
@backDeployed(before: iOS 99.0) public func laterThrowing(_ s: consuming String) async throws -> String
@backDeployed(before: iOS 99.0) public func quiet(_ n: Int) throws(Never) -> String
@backDeployed(before: iOS 99.0) public func through(_ f: () throws -> Int) rethrows -> Int
@backDeployed(before: iOS 99.0) public func packs<each T>(_ n: Int, _ t: repeat each T) -> (Int, repeat each T)
public final class Thing {
    @backDeployed(before: iOS 99.0) public convenience init(late n: Int)
    @backDeployed(before: iOS 99.0) public final func me() -> Thing
}
public struct Box<T> {
    var t: T
    public struct Inner<V: Equatable> {
        var v: V
        @backDeployed(before: iOS 99.0) public mutating func both<U>(_ u: __owned U) throws -> (T, V, Int, U) where T: Equatable
    }
    @backDeployed(before: iOS 99.0) public func with<U>(_ u: U) -> (T, U)
    @backDeployed(before: iOS 99.0) public init(late t: T)
}
@frozen public struct Point {
    var x: Int
    @backDeployed(before: iOS 99.0) public mutating func move(_ n: Int)
    @backDeployed(before: iOS 99.0) public static func make() -> Point
    @backDeployed(before: iOS 99.0) public var twice: Int { get set _modify }
    @backDeployed(before: iOS 99.0) public subscript(_ i: Int) -> String { get set }
}
