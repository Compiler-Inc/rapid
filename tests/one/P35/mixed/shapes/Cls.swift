import Foundation
class Cls: NSObject { @objc var cls: AnyClass = NSObject.self; @objc var t: NSObject.Type = NSString.self; @objc var sel: Selector = #selector(NSObject.isEqual(_:)); @objc func me() -> Self { self } }
