let shelf = Shelf()
print(places(shelf))
print(generic(shelf, "ab", "abcd") { $0.count })
print(generic(shelf, [1.5], []) { $0.count })
shelf.lines.forEach { print($0) }
closing()
unheld()
