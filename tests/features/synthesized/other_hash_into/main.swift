func eq<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }
func hs<T: Hashable>(_ a: T, _ b: T) -> Int { Set([a, b]).count }
print(hs(Tag(x: 1), Tag(x: 1)), hs(Tag(x: 1), Tag(x: 2)))
