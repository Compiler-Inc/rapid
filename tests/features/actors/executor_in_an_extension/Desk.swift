actor Desk {
    var n = 0
    func add() -> Int { MainActor.assertIsolated(); n += 1; return n }
}
actor Own {
    var n = 0
    func unownedExecutor(_ k: Int) -> Int { n += k; return n }
    func away() -> Int { n += 1; return n }
}
