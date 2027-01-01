func eq<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }
func hs<T: Hashable>(_ a: T, _ b: T) -> Int { Set([a, b]).count }
print(eq(Bag("a", 1), Bag("a", 1)), hs(Bag("a", 1), Bag("a", 1)), hs(Bag("a", 1), Bag("b", 1)))
