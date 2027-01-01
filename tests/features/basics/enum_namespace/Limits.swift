enum Limits {
    static let most = 88

    static func clamp(_ n: Int) -> Int {
        return n > most ? most : n
    }
}
