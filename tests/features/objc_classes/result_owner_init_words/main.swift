import Foundation
func go(_ m: any Maker) { for _ in 0..<20 { autoreleasepool { precondition(m.initThing().n + m.other().n + m.initialThing().n == 6) } }; print("live", live) }
do { let s = Shop(); go(s); ask(s) }; do { let d = Dyn(); dyn(d); autoreleasepool { print(d.initMe().n); d.initNothing() } }; print("live", live)
