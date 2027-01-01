import Foundation
class A: NSObject { @objc required init(p: Int) { super.init() } }
class B: A { required init(p: Int) { super.init(p: p) } }
