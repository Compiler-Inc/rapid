struct MissingInstance {
    let seed = 7
    static let value: Int = {
        func read() -> Int { seed }
        return read()
    }()
}
