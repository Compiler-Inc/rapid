struct Receiver {
    static let seed = 4
    static let value: Int = {
        func read(_ n: Int = self.seed) -> Int { n }
        return read()
    }()
}
