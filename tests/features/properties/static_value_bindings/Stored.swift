struct Stored {
    static let seed = 7
    static let value: Int = {
        let `self` = Self.seed + 1
        func read() -> Int { self }
        return read() + { [self] in self }()
    }()
}

class Root {
    struct Detail { let seed = 12 }
    class var seed: Int { 30 }
    static let value: Int = {
        func read() -> Int { seed + Self.Detail().seed }
        return read()
    }()
    lazy var current: Int = { Self.seed }()
}

class Child: Root {
    override class var seed: Int { 40 }
}
