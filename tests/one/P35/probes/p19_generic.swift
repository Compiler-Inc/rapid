import Foundation
class G<T>: NSObject { var t: T; var n: Int = 0; @objc var o: Int = 0; init(t: T) { self.t = t; super.init() }; func f() {} ; @objc func og() {} }
class GS: G<Int> { var k: Int = 0; @objc func foo() {} }
class GF<T: AnyObject>: NSObject { var t: T?; deinit {} }
class GN<T>: NSObject {}
func mk() -> [AnyObject] { [G<String>(t: ""), GS(t: 3), GF<NSObject>(), GN<Int>()] }
