// module: Swift
public typealias AnyObject = Builtin.AnyObject
public typealias AnyClass = AnyObject.Type
public typealias Void = ()
public protocol Copyable {}
public protocol Escapable {}
@_marker public protocol Sendable {}
@_marker public protocol BitwiseCopyable {}
@frozen public struct Int { var _value: Builtin.Int64 }
@frozen public struct UInt { var _value: Builtin.Int64 }
@frozen public struct Int8 { var _value: Builtin.Int8 }
@frozen public struct UInt8 { var _value: Builtin.Int8 }
@frozen public struct Int16 { var _value: Builtin.Int16 }
@frozen public struct UInt16 { var _value: Builtin.Int16 }
@frozen public struct Int32 { var _value: Builtin.Int32 }
@frozen public struct UInt32 { var _value: Builtin.Int32 }
@frozen public struct Int64 { var _value: Builtin.Int64 }
@frozen public struct UInt64 { var _value: Builtin.Int64 }
@frozen public struct Bool { var _value: Builtin.Int1 }
@frozen public struct Float { var _value: Builtin.FPIEEE32 }
@frozen public struct Double { var _value: Builtin.FPIEEE64 }
@frozen public struct String { var _bits: UInt64; var _object: Builtin.BridgeObject }
@frozen public struct Substring { var _base: String; var _low: UInt64; var _high: UInt64 }
@frozen public struct Character { var _str: String }
@frozen public enum Never {}
@frozen public enum Optional<Wrapped: ~Copyable>: ~Copyable { case none; case some(Wrapped) }
extension Optional: Copyable where Wrapped: Copyable {}
@frozen public enum Result<Success, Failure: Error> { case success(Success); case failure(Failure) }
public protocol Error: Sendable {}
public protocol Equatable { static func == (lhs: Self, rhs: Self) -> Bool }
public protocol Hashable: Equatable { func hash(into hasher: inout Hasher); var hashValue: Int { get } }
public protocol Comparable: Equatable { static func < (lhs: Self, rhs: Self) -> Bool }
public protocol CustomStringConvertible { var description: String { get } }
public protocol RawRepresentable { associatedtype RawValue; init?(rawValue: RawValue); var rawValue: RawValue { get } }
public protocol CaseIterable { associatedtype AllCases; static var allCases: AllCases { get } }
public protocol IteratorProtocol { associatedtype Element; mutating func next() -> Element? }
public protocol Sequence<Element> { associatedtype Element; associatedtype Iterator: IteratorProtocol; __consuming func makeIterator() -> Iterator }
public protocol Encodable { func encode(to encoder: any Encoder) throws }
public protocol Decodable { init(from decoder: any Decoder) throws }
public typealias Codable = Encodable & Decodable
public protocol Encoder {}
public protocol Decoder {}
@frozen public struct Hasher { var _a: UInt64 }
@frozen public struct AnyHashable { var _box: any Equatable }
@frozen public struct Array<Element> { var _buffer: Builtin.BridgeObject }
extension Array: Sequence { public typealias Iterator = AnyIterator<Element>; public func makeIterator() -> AnyIterator<Element> }
@frozen public struct Dictionary<Key: Hashable, Value> { var _variant: Builtin.BridgeObject }
@frozen public struct Set<Element: Hashable> { var _variant: Builtin.BridgeObject }
extension Int: Hashable, Comparable {}
extension String: Hashable, Comparable {}
extension Bool: Hashable {}
extension Double: Hashable {}
extension Never: Error {}
@frozen public struct ClosedRange<Bound: Comparable> { public let lowerBound: Bound; public let upperBound: Bound }
public class AnyKeyPath {}
public class PartialKeyPath<Root>: AnyKeyPath {}
public class KeyPath<Root, Value>: PartialKeyPath<Root> {}
@frozen public struct UnsafePointer<Pointee: ~Copyable> { var _rawValue: Builtin.RawPointer }
@frozen public struct UnsafeMutablePointer<Pointee: ~Copyable> { var _rawValue: Builtin.RawPointer }
@frozen public struct UnsafeRawPointer { var _rawValue: Builtin.RawPointer }
@frozen public struct UnsafeMutableRawPointer { var _rawValue: Builtin.RawPointer }
@frozen public struct UnsafeBufferPointer<Element> { let _position: UnsafePointer<Element>?; public let count: Int }
@frozen public struct ObjectIdentifier { let _value: Builtin.RawPointer }
@frozen public struct ContiguousArray<Element> { var _buffer: Builtin.NativeObject }
@frozen public struct AutoreleasingUnsafeMutablePointer<Pointee> { var _rawValue: Builtin.RawPointer }
@frozen public struct OpaquePointer { var _rawValue: Builtin.RawPointer }
@frozen public struct Unmanaged<Instance: AnyObject> { unowned(unsafe) var _value: Instance }
public class _AnyIteratorBoxBase<Element> {}
@frozen public struct AnyIterator<Element> { var _box: _AnyIteratorBoxBase<Element> }
public protocol _ObjectiveCBridgeable {
  associatedtype _ObjectiveCType: AnyObject
  func _bridgeToObjectiveC() -> _ObjectiveCType
}
@frozen public struct Float16 { public var _value: Builtin.FPIEEE16 }
public protocol SIMDScalar { associatedtype SIMD2Storage; associatedtype SIMD4Storage }
@frozen public struct SIMD2<Scalar: SIMDScalar> { public var _storage: Scalar.SIMD2Storage }
@frozen public struct SIMD3<Scalar: SIMDScalar> { public var _storage: Scalar.SIMD4Storage }
@frozen public struct SIMD4<Scalar: SIMDScalar> { public var _storage: Scalar.SIMD4Storage }
extension Float: SIMDScalar {
  @frozen public struct SIMD2Storage { public var _value: Builtin.Vec2xFPIEEE32 }
  @frozen public struct SIMD4Storage { public var _value: Builtin.Vec4xFPIEEE32 }
}
extension Int32: SIMDScalar {
  @frozen public struct SIMD2Storage { public var _value: Builtin.Vec2xInt32 }
  @frozen public struct SIMD4Storage { public var _value: Builtin.Vec4xInt32 }
}
// module: _Concurrency
import Swift
public protocol Actor: AnyObject, Sendable { nonisolated var unownedExecutor: UnownedSerialExecutor { get } }
@frozen public struct UnownedSerialExecutor { var executor: Builtin.Executor }
@frozen public struct UnownedJob { var context: Builtin.Job }
@frozen public struct UnsafeContinuation<T, E> { var context: Builtin.RawUnsafeContinuation }
public protocol GlobalActor { associatedtype ActorType: Actor; static var shared: ActorType { get } }
@globalActor public final actor MainActor: GlobalActor { public static let shared: MainActor }
// module: ObjectiveC
import Swift
@objc open class NSObject { public init(); open func copy() -> Any; open func isEqual(_ object: Any?) -> Bool; open var description: String { get } }
@frozen public struct Selector { var ptr: OpaquePointer }
@frozen public struct ObjCBool { var _value: Bool }
// module: CoreFoundation
import Swift
import ObjectiveC
public class CFString {}
@frozen public struct CGFloat { public var native: Double }
@frozen public struct CGSize { public var width: CGFloat; public var height: CGFloat }
@frozen public struct CGPoint { public var x: CGFloat; public var y: CGFloat }
@frozen public struct CGRect { public var origin: CGPoint; public var size: CGSize }
// module: Foundation
import Swift
@_exported import ObjectiveC
@_exported import CoreFoundation
@objc open class NSString: NSObject {}
@objc open class NSArray: NSObject {}
@objc open class NSDictionary: NSObject {}
@objc open class NSSet: NSObject {}
@objc open class NSDate: NSObject {}
@objc open class NSURL: NSObject {}
@objc open class NSData: NSObject {}
@objc open class NSIndexPath: NSObject {}
@objc open class NSNotification: NSObject {}
@objc open class NSError: NSObject {}
@frozen public struct _NSRange { public var location: Int; public var length: Int }
public typealias NSRange = _NSRange
public struct Date { var _time: Double }
public struct URL { var _url: NSURL }
@frozen public struct Data { var _a: NSData }
public struct IndexPath { var _a: Int }
public struct Notification { var _a: Any }
extension String: _ObjectiveCBridgeable { public typealias _ObjectiveCType = NSString; public func _bridgeToObjectiveC() -> NSString }
extension Array: _ObjectiveCBridgeable { public typealias _ObjectiveCType = NSArray; public func _bridgeToObjectiveC() -> NSArray }
extension Dictionary: _ObjectiveCBridgeable { public typealias _ObjectiveCType = NSDictionary; public func _bridgeToObjectiveC() -> NSDictionary }
extension Set: _ObjectiveCBridgeable { public typealias _ObjectiveCType = NSSet; public func _bridgeToObjectiveC() -> NSSet }
extension Date: _ObjectiveCBridgeable { public typealias _ObjectiveCType = NSDate; public func _bridgeToObjectiveC() -> NSDate }
extension URL: _ObjectiveCBridgeable { public typealias _ObjectiveCType = NSURL; public func _bridgeToObjectiveC() -> NSURL }
extension Data: _ObjectiveCBridgeable { public typealias _ObjectiveCType = NSData; public func _bridgeToObjectiveC() -> NSData }
extension IndexPath: _ObjectiveCBridgeable { public typealias _ObjectiveCType = NSIndexPath; public func _bridgeToObjectiveC() -> NSIndexPath }
extension Notification: _ObjectiveCBridgeable { public typealias _ObjectiveCType = NSNotification; public func _bridgeToObjectiveC() -> NSNotification }
// module: Imported
// What probe/e_objc.h declares, as the importer of the stock compiler shows it. with_headers.h knows what the header says.
import Swift
import ObjectiveC
import CoreFoundation
import Foundation
@frozen public struct CPlain { public var a: Int32; public var b: Double; public init(a: Int32, b: Double); public init() }
@frozen @objc public enum KEnum: Int { case A; case B }
@frozen public struct KOpts { public let rawValue: UInt }
@frozen public struct KName { var _rawValue: NSString; public var rawValue: String { get }; public init(rawValue: String) }
public func c_int(_ a: Int32, _ b: Double, _ c: Bool) -> Int32
public func c_void()
public func c_plain(_ a: CPlain, _ b: UnsafePointer<CPlain>, _ c: UnsafeMutablePointer<CPlain>) -> CPlain
public func c_enum(_ a: KEnum, _ b: KOpts) -> KEnum
public func c_str(_ a: UnsafePointer<Int8>, _ b: UnsafeMutablePointer<Int8>?) -> UnsafePointer<Int8>
public func c_fn(_ f: @escaping @convention(c) (Int32) -> Void, _ ctx: UnsafeMutableRawPointer?)
public func c_blk(_ f: @escaping (Int32) -> Void, _ g: ((String, Any) -> Void)?)
public func c_blk_ne(_ f: (String) -> Void)
public func c_obj(_ a: String, _ b: [String], _ c: Any, _ d: Any?) -> String
public func c_cf_get(_ a: CFString) -> Unmanaged<CFString>
public func c_cf_ret(_ a: CFString, _ b: AnyObject) -> CFString
public func CMyCreateThing(_ a: __owned CFString) -> Unmanaged<CFString>
public func CMyCopyThing(_ a: CFString) -> CFString
public func CMyGetThing(_ a: CFString) -> CFString
public func c_rect(_ a: CGRect, _ b: CGFloat) -> CGRect
public func c_cls(_ a: AnyClass) -> AnyClass
public func c_sel(_ a: Selector) -> Selector
public func c_name(_ a: KName) -> KName
public func c_ret(_ a: __owned Any) -> Any
@objc public protocol OProto: AnyObject { func req(_ s: String) }
@objc open class OBase: NSObject {
  public override init()
  public init(name n: String, count c: Int)
  public init(path p: String) throws
  public init(number n: Int)
  open class func shared() -> Self
  open func plain()
  open func str(_ s: String) -> String
  open func ostr(_ s: String?) -> String?
  open func arr(_ s: [String], dict d: [String: Any]) -> [String]
  open func any(_ x: Any) -> Any
  open func save(_ p: String) throws
  open func load() throws -> String
  open func flag(_ b: Bool) -> Bool
  open func cb(_ h: @escaping (String, (any Error)?) -> Void)
  open func cbne(_ h: (Any) -> Void)
  open func fetch() async throws -> String
  open func wait() async
  open func copyThing() -> OBase
  open func newThing() -> OBase
  open func mutableCopyThing() -> OBase
  open func initThing(_ x: Int32) -> OBase
  open func retd() -> OBase
  open func eat(_ x: __owned OBase)
  open func selfeat()
  open func inner() -> UnsafeMutableRawPointer
  open func utf() -> UnsafePointer<Int8>
  open func rect(_ r: CGRect) -> CGRect
  open func k(_ c: AnyClass) -> AnyClass
  open func proto(_ p: any OProto) -> any OProto
  open func nm(_ n: KName) -> KName
  open func en(_ e: KEnum, opt o: KOpts) -> KEnum
  open func out(_ o: AutoreleasingUnsafeMutablePointer<NSString?>, num n: UnsafeMutablePointer<Int>)
  open func blockret() -> (Int32) -> Void
  open var name: String { get set }
  open var next: OBase? { get set }
  open var del: (any OProto)? { get set }
  open var count: Int { get set }
  open var handler: ((Int) -> Void)? { get set }
  open class var cur: OBase { get }
  open subscript(i: UInt) -> Any { get set }
}
@objc open class OGen<T: AnyObject>: NSObject { open func get() -> T; open func put(_ x: T); open func all() -> [T] }
@objc open class Blk: NSObject {
  open func mapString(_ f: @escaping (String, Bool) -> String)
  open func lastProblem() -> any Error
  open func when() -> Date
  open func handler() -> (String) -> Void
  open func maker() -> () -> String
  open var title: String { get set }
  open var list: [String]? { get set }
  open var newest: NSObject { get }
  open var newThing: NSObject { get }
  open func load(_ n: Int) async -> (String, Bool)
  open func save(_ n: Int) async throws -> String
}
// What probe/c_registers.h declares.
@frozen public struct F4 { public var x: Float; public var y: Float; public var z: Float; public var w: Float }
@frozen public struct F5 { public var x: Float; public var y: Float; public var z: Float; public var w: Float; public var v: Float }
@frozen public struct DF { public var x: Double; public var y: Float }
@frozen public struct V2 { public var a: SIMD4<Float>; public var b: SIMD4<Float> }
@frozen public struct VD { public var a: SIMD2<Float>; public var b: Double }
@frozen public struct V3 { public var a: SIMD3<Float> }
@frozen public struct UF { public var a: Float; public var b: (Float, Float, Float) }
@frozen public struct UI { public var a: Float; public var b: Int32 }
@frozen public struct BF { public var a: Float }
@frozen public struct AL { public var a: Float; public var b: Float }
@frozen public struct NF { public var p: NFP; public var c: (Float, Float) }
@frozen public struct NFP { public var a: Float; public var b: Float }
@frozen public struct H2 { public var a: Float16; public var b: Float16 }
@frozen public struct VI { public var v: SIMD4<Float>; public var n: Int32 }
@frozen public struct VM { public var a: SIMD2<Float>; public var b: SIMD2<Int32> }
@frozen public struct C3 { public var c: (Int8, Int8, Int8) }
@frozen public struct M4 { public var columns: (SIMD4<Float>, SIMD4<Float>, SIMD4<Float>, SIMD4<Float>) }
@frozen public struct W16 { public var rawValue: Int16 }
@frozen public struct NO {}
public enum E8: Int8 { case a }
public func r_i8(_ a: Int8) -> Int8
public func r_u8(_ a: UInt8) -> UInt8
public func r_i16(_ a: Int16) -> Int16
public func r_u16(_ a: UInt16) -> UInt16
public func r_bool(_ a: Bool) -> Bool
public func r_w16(_ a: W16) -> W16
public func r_f4(_ a: F4) -> F4
public func r_f5(_ a: F5) -> F5
public func r_df(_ a: DF) -> DF
public func r_v2(_ a: V2) -> V2
public func r_vd(_ a: VD) -> VD
public func r_v3(_ a: V3) -> V3
public func r_uf(_ a: UF) -> UF
public func r_ui(_ a: UI) -> UI
public func r_bf(_ a: BF) -> BF
public func r_al(_ a: AL) -> AL
public func r_nf(_ a: NF) -> NF
public func r_h2(_ a: H2) -> H2
public func r_vi(_ a: VI) -> VI
public func r_vm(_ a: VM) -> VM
public func r_c3(_ a: C3) -> C3
public func r_mm(_ a: M4) -> M4
public func r_no(_ a: NO) -> NO
public func r_e8(_ a: E8) -> E8
// module: CoreGraphics
@_exported import CoreFoundation
@_exported import Imported
