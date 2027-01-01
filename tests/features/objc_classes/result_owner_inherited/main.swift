import Foundation
func go(_ m: any Leaf) { for _ in 0..<20 { autoreleasepool { precondition(m.root().n + m.opt!().n + type(of: m).made().n + m.copyLeaf().n > 0) } }; print("live", live) }
for m in [Shop(), Further(), Last()] { go(m); ask(m) }
