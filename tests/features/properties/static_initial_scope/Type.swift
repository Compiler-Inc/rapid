class MissingMetatype {
    static let seed = 7
    static let value: Int = {
        func read() -> Int { Self.seed }
        return read()
    }()
}
