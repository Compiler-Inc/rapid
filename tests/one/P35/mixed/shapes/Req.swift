import Foundation
class Req: NSObject { var n = 0; @objc required init(n: Int) { self.n = n } }
class ReqB: Req { var k = 5 }
func made(_ t: Req.Type) -> Req { t.init(n: 3) }
