// The part of the standard library that the trees of this folder name.
// module: Swift
@frozen public enum Never {}
@_marker public protocol Sendable {}
@_marker public protocol Copyable {}
@_marker public protocol Escapable {}
@frozen public struct Int { @usableFromInline var _value: Builtin.Int64 }
@frozen public struct Int32 { @usableFromInline var _value: Builtin.Int32 }
@frozen public struct Bool { @usableFromInline var _value: Builtin.Int1 }
@frozen public struct String {
    var _object: Builtin.BridgeObject
    var _count: Builtin.Int64
}
@frozen public enum Optional<Wrapped> { case none; case some(Wrapped) }
public protocol Error {}
// module: _Concurrency
@frozen public struct UnownedSerialExecutor { @usableFromInline var executor: Builtin.Executor; public init(_ executor: Builtin.Executor) }
public protocol Actor: class { nonisolated var unownedExecutor: UnownedSerialExecutor { get } }
public protocol TaskExecutor: class {}
// In the library ActorType is an Actor; the source reader does not get through that circle yet (MainActor is its own one).
public protocol GlobalActor {
    associatedtype ActorType
    static var shared: ActorType { get }
}
@globalActor final public actor MainActor: GlobalActor {
    public static let shared: MainActor
    nonisolated final public var unownedExecutor: UnownedSerialExecutor { get }
}
extension MainActor: Actor {}
public func _checkExpectedExecutor(_filenameStart: Builtin.RawPointer, _filenameLength: Builtin.Word, _filenameIsASCII: Builtin.Int1, _line: Builtin.Word, _executor: Builtin.Executor)
