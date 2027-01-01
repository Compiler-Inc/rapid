import Foundation
func go(_ m: any Maker) { for _ in 0..<20 { autoreleasepool { precondition(m.a.n + m.newB.n + m.c.n + m.newD.n == 10) } }; print("live", live) }
go(Shop()); ask(Shop()); own(Own())
let o = Own(); for s in ["copyA", "copyC", "newD"] { autoreleasepool { let r = o.perform(NSSelectorFromString(s))!.takeRetainedValue() as! Item; print(r.n) } }; print("live", live)
autoreleasepool { let r = o.perform(NSSelectorFromString("plainB"))!.takeUnretainedValue() as! Item; print(r.n) }; print("live", live)
