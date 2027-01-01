func eq<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }
func hs<T: Hashable>(_ a: T, _ b: T) -> Int { Set([a, b]).count }
print(eq(Line(1, "a"), Line(1, "b")), hs(Line(1, "a"), Line(1, "b")), Line(1, "a") == Line(1, "b"))
