final class Sub: Base {
    struct Inner: Equatable { let k: Kind; static func == (a: Inner, b: Inner) -> Bool { a.k.s == b.k.s } }
}
struct Free: Hashable { let k: Side; enum Side: Hashable { case a(Int), b } }
