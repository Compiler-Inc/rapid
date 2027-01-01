import Foundation
final class F: NSObject { var n = 0; let tag = Tag("F"); init(n: Int) { self.n = n }; init(t: Int) throws { super.init(); if t < 0 { throw Bad.low } }
 @objc convenience init(m: Int) { self.init(n: m) }
 @objc convenience init(tm: Int) throws { try self.init(t: tm); n = 9 } }
