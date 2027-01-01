import Foundation
func go(_ m: any Maker) { print(m.thing().n, m.item.n, m.newPlain().n) }
autoreleasepool { go(Shop()) }
autoreleasepool { ask(Shop()) }
print("end")
