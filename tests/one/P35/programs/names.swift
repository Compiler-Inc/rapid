import Foundation
@objc(Renamed) public class R0: NSObject { @objc public var v: Int = 0; var w: Int = 0 }
@objc public class R1: NSObject {}
public class Outer: NSObject { public class Inner: NSObject { public class Deep: NSObject {} } ; private class Pr: NSObject {} }
public struct SOut { public class In: NSObject {} ; @objc(SOutNamed) public class In2: NSObject {} }
enum EOut { class In: NSObject {} }
class LongerNameHere: NSObject {}
@objc(R3Sub) class R3: R0 { override var v: Int { get { 3 } set {} } }
extension Outer { class InExt: NSObject {} }
private class PrivTop: NSObject { class Nest: NSObject {} }
public func keep() -> [AnyObject] { [PrivTop.Nest(), PrivTop()] }
