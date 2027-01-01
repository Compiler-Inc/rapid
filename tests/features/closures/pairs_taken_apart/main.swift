print(one { a, b in a * b }, one({ $0 - $1 }))
print([1: 2, 3: 4].map { $0 * $1 }.sorted())
print(total { 1 }, (try? total { try fail(true) }) as Any, (try? total { try fail(false) }) as Any)
