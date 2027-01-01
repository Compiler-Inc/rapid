import Foundation
class Conv: NSObject { var n = 0; @objc init(n: Int) { self.n = n }; @objc convenience init(m: Int) { self.init(n: m + 1) } }
class ConvB: Conv { var k = 5 }
