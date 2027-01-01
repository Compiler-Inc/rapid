struct MissingReceiver {
    static let seed = 7
    static let value: Int = {
        func read() -> Int { self.seed }
        return read()
    }()
}
