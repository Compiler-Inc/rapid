func eq<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }
print(eq(Line(1, "a"), Line(1, "b")), Line(1, "a") == Line(1, "b"), eq(Line(1, "a"), Line(2, "a")))
