import Foundation
func go(_ m: any Maker) { for _ in 0..<50 { autoreleasepool { let x = m.newItem(); precondition(x.n > 0) } }; print("live", live) }
autoreleasepool { go(Shop()) }; autoreleasepool { ask(Shop()) }; print("live", live)
