import Foundation
class C: NSObject { var n = 0; let tag: Tag; @objc init(n: Int) { self.n = n; tag = Tag("n") }; init(q: [Int]) { n = q.count; tag = Tag("q") }
 @objc init(t: Int) throws { tag = Tag("t"); super.init(); if t < 0 { throw Bad.low } }
 convenience init(plain: Int) { self.init(q: [plain]) }
 @objc convenience init(a: Int) { self.init(q: [a, a]) }
 @objc convenience init(b: Int) { self.init(plain: b); n += 10 }
 @objc convenience init?(k: Int) { if k < 0 { return nil }; self.init(a: k) }
 @objc convenience init(th: Int) throws { if th == 7 { throw Bad.seven }; try self.init(t: th) }
 @objc convenience init(two: Int) { self.init(k: two)! }
 convenience init(four: Int) { self.init(n: four) }
 @objc convenience init(five: Int) { self.init() }
 @objc convenience init?(way: Int) { if way == 0 { self.init(n: 0) } else if way == 1 { self.init(q: []) } else { return nil } }
 override convenience init() { self.init(n: 1) } }
