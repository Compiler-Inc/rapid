// module: Swift
public typealias AnyObject = Builtin.AnyObject
public typealias Void = ()
public protocol Copyable {}
public protocol Escapable {}
@_marker public protocol Sendable {}
@frozen public struct Int { var _value: Builtin.Int64 }
@frozen public struct Int8 { var _value: Builtin.Int8 }
@frozen public struct UInt8 { var _value: Builtin.Int8 }
@frozen public struct Int16 { var _value: Builtin.Int16 }
@frozen public struct UInt16 { var _value: Builtin.Int16 }
@frozen public struct Int32 { var _value: Builtin.Int32 }
@frozen public struct UInt32 { var _value: Builtin.Int32 }
@frozen public struct UInt64 { var _value: Builtin.Int64 }
@frozen public struct Bool { var _value: Builtin.Int1 }
@frozen public struct Float { var _value: Builtin.FPIEEE32 }
@frozen public struct Double { var _value: Builtin.FPIEEE64 }
@frozen public struct String { var _bits: UInt64; var _object: Builtin.BridgeObject }
@frozen public enum Never {}
@frozen public enum Optional<Wrapped> { case none; case some(Wrapped) }
@frozen public enum Result<Success, Failure: Error> { case success(Success); case failure(Failure) }
public protocol Error: Sendable {}
public protocol Hashable {}
@frozen public struct Array<Element> { var _buffer: Builtin.BridgeObject }
@frozen public struct Dictionary<Key: Hashable, Value> { var _variant: Builtin.BridgeObject }
@frozen public struct Set<Element: Hashable> { var _variant: Builtin.BridgeObject }
extension Int: Hashable {}
extension String: Hashable {}
extension Never: Error {}
