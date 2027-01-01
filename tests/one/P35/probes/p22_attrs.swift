import Foundation
@_objcRuntimeName(RtName) class N2: NSObject { @objc func x() {} }
@available(iOS 26, *) @objc(Ab_c) final class N3: NSObject {}
actor N4: NSObject { var x = 0; @objc nonisolated func f() {} }
@objcMembers class N5: NSObject { let l = 1; static var s = 1; func g<T>(_ t: T) {}; var o: Int? ; var c: Int { get async { 1 } }; subscript(x: Int) -> Int { 1 } ; init(q: Int) {} }
class N6: N5 { var more = 1; func h() {} }
@dynamicMemberLookup class N7: NSObject { subscript(dynamicMember s: String) -> Int { 1 } }
class N8: NSObject, @unchecked Sendable { override class func automaticallyNotifiesObservers(forKey k: String) -> Bool { false } }
@propertyWrapper struct W<T> { var wrappedValue: T; var projectedValue: Int { 1 } }
class N9: NSObject { @W var a: Int = 1; @W @objc var b: String = "" ; @objc @W var c: NSObject? = nil }
class N11: NSObject { override func value(forKey k: String) -> Any? { nil }; private override init() {} ; @objc fileprivate var fp = 1 }
