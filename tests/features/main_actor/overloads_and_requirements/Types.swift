struct Panel: Shows {
    func show(_ x: Int) -> Bool { onMain() }
    func show(_ x: String) async -> Bool { onMain() }
    func put(_ x: Int) async -> Bool { onMain() }
    func put<T: StringProtocol>(_ x: T) async -> Bool { onMain() }
    func fill(_ x: String) async -> Bool { onMain() }
}

@MainActor final class Walker: Goes {
    nonisolated init() {}
    nonisolated func go(_ x: Int) -> Bool { x > 0 }
    func go(_ x: String) -> Bool { onMain() }
}

struct Late {
    func show(_ x: Int) -> Bool { true }
    func put(_ x: Int) async -> Bool { onMain() }
}

extension Late: Shows {}
