actor Store {
    init() {}

    struct Item {
        var n = 4
        nonisolated init() {}
        func place() async -> Bool { onMain() }
        func twice() -> Int { n * 2 }
    }

    enum Kind {
        static func place() async -> Bool { onMain() }
    }

    static func place() async -> Bool { onMain() }
    func sum() -> Int { Item().twice() }
}

nonisolated struct Free {
    struct Inner {
        nonisolated init() {}
        func place() async -> Bool { onMain() }
    }
}

extension Free {
    func place() async -> Bool { onMain() }

    struct Added {
        nonisolated init() {}
        func place() async -> Bool { onMain() }
    }
}

struct Plain {
    struct Inner {
        nonisolated init() {}
        func place() async -> Bool { onMain() }
    }
}
