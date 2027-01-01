import Foundation

class Worker: NSObject {
    @objc class func ping() -> NSString { "pong" }
    @objc class func echo(_ text: NSString) -> NSString { ("echo:" + (text as String)) as NSString }
}

func invoke(_ cls: NSObject.Type, _ name: String) -> String? {
    let sel = NSSelectorFromString(name)
    guard cls.responds(to: sel) else { return nil }
    return cls.perform(sel)?.takeUnretainedValue() as? String
}

func invokeOptional(_ cls: NSObject.Type?, _ name: String) -> String? {
    cls?.perform(NSSelectorFromString(name))?.takeUnretainedValue() as? String
}

func invokeWith(_ cls: NSObject.Type, _ name: String, _ arg: Any) -> String? {
    cls.perform(NSSelectorFromString(name), with: arg)?.takeUnretainedValue() as? String
}

func isProxyType(_ cls: NSObject.Type) -> Bool {
    cls.isProxy()
}

func bindPerform(_ cls: NSObject.Type) -> (Selector?) -> Unmanaged<AnyObject>? {
    cls.perform
}
