import Foundation
func go(_ m: any Maker) { for _ in 0..<50 { autoreleasepool { let x = m.thing(); precondition(x.n > 0) } }; print(m.thing().n) }
go(Shop()); go(Big()); ask(Big())
