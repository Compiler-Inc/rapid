func eq<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }
func hs<T: Hashable>(_ a: T, _ b: T) -> Int { Set([a, b]).count }
print(eq(Tri(1, 2, 3, 4), Tri(1, 2, 3, 4)), eq(Tri(1, 2, 3, 4), Tri(1, 2, 3, 5)))
