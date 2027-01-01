import Foundation
@objc(Renamed) public class R0: NSObject { @objc public var v: Int = 0; var w = 0 }
@objc public class R1: NSObject {}
@objcMembers public class R2: NSObject { public var v: Int = 0; public func f() {}; var i = 0; private var p = 0 ; func tup(_ x: (Int, Int)) {} }
public class Outer: NSObject { public class Inner: NSObject { public class Deep: NSObject {} } ; private class Pr: NSObject {} }
public struct SOut { public class In: NSObject {} ; @objc(SOutNamed) public class In2: NSObject {} }
enum EOut { class In: NSObject {} }
class Ünï: NSObject {}
class LongerNameHere: NSObject {}
@objc(R3Sub) class R3: R0 { override var v: Int { get { 3 } set {} } }
func loc() -> AnyObject { class Local: NSObject {}; return Local() }
extension Outer { class InExt: NSObject {} }
extension NSString { class InNS: NSObject {} }
private class PrivTop: NSObject { class Nest: NSObject {} }
public func keep() -> [AnyObject] { [PrivTop.Nest(), PrivTop()] }
