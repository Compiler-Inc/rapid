func eq<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }
func hs<T: Hashable>(_ a: T, _ b: T) -> Int { Set([a, b]).count }
print(eq(Plain(1), Plain(1)), eq(Plain(1), Plain(2)), Meter(1) == Meter(1))
