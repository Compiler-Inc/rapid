final class LeafBox {
    let value: Int
    init(value: Int) { self.value = value }

    static func withSeed<T>(_ body: (Int) -> T) -> T {
        return body(7)
    }

    static var sample: Self {
        withSeed { n in
            return Self(value: n)
        }
    }

    static func maybe(_ flag: Bool) -> Self? {
        withSeed { n in
            return flag ? Self(value: n + 1) : nil
        }
    }
}

class OpenBox {
    let value: Int
    required init(value: Int) { self.value = value }

    static func withSeed<T>(_ body: (Int) -> T) -> T {
        return body(9)
    }

    static var sample: Self {
        withSeed { n in
            return Self(value: n)
        }
    }
}

final class SubBox: OpenBox {}
