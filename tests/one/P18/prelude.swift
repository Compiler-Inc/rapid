// The part of the standard library that the closures and thunks of this folder need. tests/one/prelude.swift has more, but it
// can be used only when dcl_image_conformance is there.
// module: Swift
public typealias AnyObject = Builtin.AnyObject
@_marker public protocol Copyable {}
@_marker public protocol Escapable {}
@_marker public protocol Sendable {}
@frozen public enum Never {}
@frozen public struct Int { @usableFromInline var _value: Builtin.Int64 }
@frozen public struct Bool { @usableFromInline var _value: Builtin.Int1 }
@frozen public enum Optional<Wrapped> { case none; case some(Wrapped) }
public protocol Error {}
extension Never: Error {}
public protocol Equatable {}
// module: _Concurrency
import Swift
public protocol Actor: AnyObject, Sendable {}
public protocol GlobalActor {
    associatedtype ActorType: Actor
    static var shared: ActorType { get }
}
@globalActor public final actor MainActor: GlobalActor {
    public static let shared: MainActor
}
public func _checkExpectedExecutor(_filenameStart: Builtin.RawPointer, _filenameLength: Builtin.Word, _filenameIsASCII: Builtin.Int1, _line: Builtin.Word, _executor: Builtin.Executor)
