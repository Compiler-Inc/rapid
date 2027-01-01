let shelf = Shelf([4, 5])
print(shelf[keyPath: countPath()], shelf[keyPath: firstPath(Int.self)] as Any)
print(countPath() == \Shelf<Int>.count, firstPath(Int.self) == \Shelf<Int>.first, firstPath(String.self) == \Shelf<String>.first)

let low = Low()
low.known["a"] = 3
print(low[keyPath: sizePath()], low[keyPath: keyPath("a")], low[keyPath: keyPath("b")])
print(sizePath() == \Pair<String, Int>.size, sizePath() == \Pair<String, Int>.before, keyPath("a") == \Pair<String, Int>["a"])
