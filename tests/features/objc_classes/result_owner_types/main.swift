import Foundation
func go(_ m: any Maker) { for _ in 0..<20 { autoreleasepool { precondition(m.text().count > 5 && m.list().count == 2 && m.maybe(true)!.n == 3 && m.maybe(false) == nil && (try? m.throwing(0)) == nil && (try! m.throwing(1)).n == 4 && m.newish().n == 5 && m.hidden().n == 6 && m.block()().n == 7) } }; print("live", live) }
go(Shop()); ask(Shop())
