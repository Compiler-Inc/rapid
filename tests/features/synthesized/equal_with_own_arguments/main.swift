func eq<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }
func hs<T: Hashable>(_ a: T, _ b: T) -> Int { Set([a, b]).count }
print(eq(Box(1, 1), Box(1, 2)), eq(Box(1, 1), Box(2, 1)))
