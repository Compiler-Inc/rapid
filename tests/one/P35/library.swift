// The modules of headers that the programs of this package import. The parts that Swift itself cannot say stand in the
// table of facts in main.c.
// module: ObjectiveC
import Swift
@objc public protocol NSObjectProtocol {
  @objc func isEqual(_ object: Any?) -> Bool
  @objc var hash: Int { get }
  @objc var description: String { get }
}
@objc open class NSObject: NSObjectProtocol {
  @objc public init()
  @objc open func isEqual(_ object: Any?) -> Bool
  @objc open var hash: Int { get }
  @objc open var description: String { get }
  @objc open func value(forKey key: String) -> Any?
  @objc open class func automaticallyNotifiesObservers(forKey key: String) -> Bool
}
extension NSObject: Equatable, Hashable {
  public static func == (lhs: NSObject, rhs: NSObject) -> Bool
  @nonobjc public func hash(into hasher: inout Hasher)
  @nonobjc public var hashValue: Int { get }
}
@frozen public struct Selector: ExpressibleByStringLiteral {
  internal var ptr: OpaquePointer
  public init(_ str: String)
  public init(stringLiteral value: String)
}
@frozen public struct ObjCBool: ExpressibleByBooleanLiteral, Sendable {
  internal var _value: Bool
  public init(_ value: Bool)
  public init(booleanLiteral value: Bool)
  public var boolValue: Bool { get }
}
// module: CoreFoundation
import Swift
@_originallyDefinedIn(module: "CoreGraphics", iOS 17.0) @frozen public struct CGFloat: Sendable {
  public var native: Double
  @_transparent public init(_ value: Double)
  @_transparent public init(_ value: Int)
}
extension CGFloat: ExpressibleByIntegerLiteral, ExpressibleByFloatLiteral {
  @_transparent public init(integerLiteral value: Int64)
  @_transparent public init(floatLiteral value: Double)
}
@frozen public struct CGPoint { public var x: CGFloat; public var y: CGFloat; public init(); public static var zero: CGPoint { get } }
@frozen public struct CGSize { public var width: CGFloat; public var height: CGFloat; public init(); public static var zero: CGSize { get } }
@frozen public struct CGRect { public var origin: CGPoint; public var size: CGSize; public init(); public static var zero: CGRect { get } }
// module: CoreGraphics
import Swift
@_exported import CoreFoundation
// module: Foundation
import Swift
public typealias AnyClass = AnyObject.Type
@_exported import ObjectiveC
@_exported import CoreFoundation
@frozen public struct NSRange { public var location: Int; public var length: Int; public init() }
@objc public protocol NSCopying {}
@objc public protocol NSCacheDelegate: NSObjectProtocol {}
@objc open class NSString: NSObject {}
@objc open class NSArray: NSObject {}
@objc open class NSDictionary: NSObject {}
@objc open class NSSet: NSObject {}
@objc open class NSNumber: NSObject {}
@objc open class NSURL: NSObject {}
@objc open class NSDate: NSObject {}
@objc open class NSData: NSObject {}
@objc open class URLResponse: NSObject {}
@objc open class UserDefaults: NSObject {}
@objc open class NSError: NSObject {}
extension NSString: ExpressibleByStringLiteral { public convenience init(stringLiteral value: String) }
extension NSError: Error {}
public struct URL { internal var _u: AnyObject }
public struct Date { internal var _time: Double }
@frozen public struct Data { internal var _low: UInt64; internal var _high: UInt64 }
extension String: _ObjectiveCBridgeable { public typealias _ObjectiveCType = NSString }
extension Array: _ObjectiveCBridgeable { public typealias _ObjectiveCType = NSArray }
extension Dictionary: _ObjectiveCBridgeable { public typealias _ObjectiveCType = NSDictionary }
extension Set: _ObjectiveCBridgeable { public typealias _ObjectiveCType = NSSet }
extension URL: _ObjectiveCBridgeable { public typealias _ObjectiveCType = NSURL }
extension Date: _ObjectiveCBridgeable { public typealias _ObjectiveCType = NSDate }
extension Data: _ObjectiveCBridgeable { public typealias _ObjectiveCType = NSData }
@objc open class NSCoder: NSObject { @objc public override init() }
@objc open class NSBundle: NSObject { @objc public override init() }
// module: UIKit
import Swift
@_exported import Foundation
@objc open class UIResponder: NSObject { @objc public override init() }
@objc open class UIView: UIResponder {
  @objc public init(frame: CGRect)
  @objc public required init?(coder: NSCoder)
  @objc public convenience init()
  @objc open func layoutSubviews()
}
// The header of this one writes no init: these are the copies that it gets of those of UIView.
@objc open class UILabel: UIView {
  @objc public init(frame: CGRect)
  @objc public required init?(coder: NSCoder)
  @objc public convenience init()
}
@objc open class UIViewController: UIResponder {
  @objc public init(nibName: String?, bundle: NSBundle?)
  @objc public required init?(coder: NSCoder)
  @objc public convenience init()
  @objc open func viewDidLoad()
}
// A declaration that lacks its copies. Nothing may be made of a class below it.
@objc open class WithoutCopies: UIView {}
