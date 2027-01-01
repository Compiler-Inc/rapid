import Foundation
open class O: NSObject { @objc open var a = 1; public var b: Bool = false }
public class P: NSObject { @objc public var a = 1; var b: Bool = false }
class I: NSObject { @objc var a = 1; var b: Bool = false }
fileprivate class F: NSObject { @objc var a = 1; var b: Bool = false }
private class Q: NSObject { @objc var a = 1 }
final class Z: NSObject { @objc var a = 1; let c: String = "q" }
public func mk() -> [AnyObject] { return [F(), Q()] }
