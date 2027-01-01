struct PairView: ~Escapable {
    var value: Int
    @_lifetime(copy self)
    mutating func assignOther(_ other: PairView) -> Self {
        self = other
        return self
    }
}
