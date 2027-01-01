// What the programs of this folder name from the library. The classes have the names that the headers give them.
// module: Swift
public typealias AnyObject = Builtin.AnyObject
public protocol Copyable {}
public protocol Escapable {}
@_marker public protocol Sendable {}
@_marker public protocol BitwiseCopyable {}
public protocol Error: Sendable {}
@frozen public struct Int { var _value: Builtin.Int64 }
@frozen public struct Int8 { var _value: Builtin.Int8 }
@frozen public struct Int16 { var _value: Builtin.Int16 }
@frozen public struct Int32 { var _value: Builtin.Int32 }
@frozen public struct UInt8 { var _value: Builtin.Int8 }
@frozen public struct UInt { var _value: Builtin.Int64 }
@frozen public struct Bool { var _value: Builtin.Int1 }
@frozen public struct Double { var _value: Builtin.FPIEEE64 }
@frozen public struct Float { var _value: Builtin.FPIEEE32 }
@frozen public struct UnsafeRawPointer { let _rawValue: Builtin.RawPointer }
@frozen public struct OpaquePointer { var _rawValue: Builtin.RawPointer }
@frozen public struct UnsafePointer<Pointee> { let _rawValue: Builtin.RawPointer }
@frozen public struct UnsafeMutablePointer<Pointee> { let _rawValue: Builtin.RawPointer }
@frozen public enum Optional<Wrapped> { case none; case some(Wrapped) }
// module: ObjectiveC
import Swift
@frozen public struct ObjCBool { var _value: Bool }
@frozen public struct Selector { var ptr: OpaquePointer }
@objc(NSObject) open class NSObject { public init() }
// module: Foundation
import Swift
import ObjectiveC
@objc(NSString) open class NSString: NSObject {}
// module: _Concurrency
import Swift
public protocol Actor: AnyObject, Sendable {}
