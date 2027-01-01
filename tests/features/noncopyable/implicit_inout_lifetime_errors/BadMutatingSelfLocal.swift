struct Token: ~Escapable {
    var value: Int
    @_lifetime(borrow source)
    init(from source: borrowing [Int]) { self.value = source.count }
    mutating func assignLocal() {
        let local = [1, 2, 3]
        self = Token(from: local)
    }
}
