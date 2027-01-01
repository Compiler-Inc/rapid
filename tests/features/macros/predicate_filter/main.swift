import Foundation

print(try names(inStock(below: 10)), try names(inStock(below: 100)))
print(try names(named), try names(tagged("home")), try names(tagged("none")))
print(try shelf.map { try pair(1).evaluate($0, 3) })
