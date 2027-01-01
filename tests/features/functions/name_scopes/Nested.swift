struct Outer {
    static let size = 2
    static let max = 5
    static let run: @Sendable () -> String = { "outer" }
    static func tag() -> String { return "outer" }

    struct Inner {
        func all() -> [String] {
            let value = tag
            return ["\(size)", "\(max)", run(), tag(), value()]
        }

        struct Deep {
            static let size = 7
            func all() -> [Int] { return [size2(), max] }
            func size2() -> Int { return Deep.size + Outer.size }
        }
    }
}

struct Box<Value> {
    static func label() -> String { return "\(Value.self)" }

    struct Part {
        func name() -> String { return label() }
    }
}

extension Outer {
    struct Added {
        var doubled: Int { return size * 2 }
    }
}
