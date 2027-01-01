// module: Probe
import Swift
import ObjectiveC
import Foundation
@objc open class NSString: NSObject {}
@objc open class NSData: NSObject {}
@objc open class NSArray: NSObject {}
extension Array: _ObjectiveCBridgeable {
  public typealias _ObjectiveCType = NSArray
  public func _bridgeToObjectiveC() -> NSArray
  public static func _forceBridgeFromObjectiveC(_ x: NSArray, result: inout [Element]?)
  public static func _conditionallyBridgeFromObjectiveC(_ x: NSArray, result: inout [Element]?) -> Bool
  public static func _unconditionallyBridgeFromObjectiveC(_ source: NSArray?) -> [Element]
}
extension String: _ObjectiveCBridgeable {
  public typealias _ObjectiveCType = NSString
  public func _bridgeToObjectiveC() -> NSString
  public static func _forceBridgeFromObjectiveC(_ x: NSString, result: inout String?)
  public static func _conditionallyBridgeFromObjectiveC(_ x: NSString, result: inout String?) -> Bool
  public static func _unconditionallyBridgeFromObjectiveC(_ source: NSString?) -> String
}
extension Optional: _ObjectiveCBridgeable {
  public typealias _ObjectiveCType = AnyObject
  public func _bridgeToObjectiveC() -> AnyObject
  public static func _forceBridgeFromObjectiveC(_ x: AnyObject, result: inout Wrapped??)
  public static func _conditionallyBridgeFromObjectiveC(_ x: AnyObject, result: inout Wrapped??) -> Bool
  public static func _unconditionallyBridgeFromObjectiveC(_ source: AnyObject?) -> Wrapped?
}
extension Data: _ObjectiveCBridgeable {
  public typealias _ObjectiveCType = NSData
  public func _bridgeToObjectiveC() -> NSData
  public static func _forceBridgeFromObjectiveC(_ x: NSData, result: inout Data?)
  public static func _conditionallyBridgeFromObjectiveC(_ x: NSData, result: inout Data?) -> Bool
  public static func _unconditionallyBridgeFromObjectiveC(_ source: NSData?) -> Data
}
@objc open class PObj: NSObject {
  @objc public init(name: String)
  @objc public init?(number: Int)
  @objc public init(tag: Int)
  @objc open func count() -> Int
  @objc open var label: String { get set }
  @objc open func setTitle(_ t: String?)
  @objc open func title() -> String
  @objc open func isOn() -> Bool
  @objc open func turn(_ on: Bool)
  @objc open func thing() -> Any
  @objc open func take(_ x: Any)
  @objc open func names() -> [String]
  @objc open func setNames(_ n: [String]?)
  @objc open func newChild() -> PObj
  @objc open class func reset()
  @objc open func load(from p: String) throws -> Data
  @objc open func save(to p: String) throws
  @objc open func run(_ b: @escaping () -> Void)
  @objc open func each(_ b: (String) -> Void)
  @objc open func makeMap() -> (Int) -> Int
  @objc open func fetch(_ n: Int) async throws -> Data
  @objc open func ping() async
  @objc open func ask() async -> String
  @objc open func pair(_ a: String?, _ b: String?) -> Int
  @objc open func maybeRun(_ b: (() -> Void)?)
  @objc open func nest(_ b: @escaping (@escaping (String) -> Void) -> Void)
  @objc open func lines(_ b: (String?, Any) -> String?)
  @objc open func report(_ e: (any Error)?)
  @objc open func lastError() -> (any Error)?
  @objc open func kind(_ c: PObj.Type) -> PObj.Type
  @objc open func find(_ p: String) throws -> String
  @objc open func child(_ p: String) throws -> PObj
  @objc open class func check(_ p: String) throws
  @objc open func dark(_ p: String) throws
  @objc open func fetchPair(_ n: Int) async throws -> (String, Int)
  @objc open func fetchMaybe() async throws -> String?
  @objc open func fetchObject() async throws -> PObj
}
@objc public protocol PDel: AnyObject, NSObjectProtocol {
  @objc optional func maybe(_ s: String) -> Int
  @objc optional func quiet()
  @objc optional var name: String { get }
}
public func PMake(_ s: String) -> String
public func PSum(_ p: UnsafePointer<Int>, _ n: Int) -> Int
public func PFill(_ p: UnsafeMutablePointer<Int>, _ n: Int)
public func PText(_ p: UnsafePointer<Int8>)
public func PRaw(_ p: UnsafeRawPointer?)
public func PCall(_ f: @convention(c) (Int) -> Int)
public var PGlobal: Int
public let PName: String
public func PError(_ p: AutoreleasingUnsafeMutablePointer<NSError?>?)
public func PStop() -> Never
public func PTwo(_ p: UnsafeMutablePointer<Int>, _ q: UnsafeMutablePointer<Int>?, _ n: Int) -> Int
