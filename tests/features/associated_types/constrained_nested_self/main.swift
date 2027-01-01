protocol Builder {}
struct Shelf: Builder {
    struct Count {
        let value: Int
    }
    let size: Int
}
extension Builder where Self == Shelf {
    static func sized(_ count: Self.Count) -> Self {
        Self(size: count.value)
    }
}
print(Shelf.sized(Shelf.Count(value: 17)).size)
