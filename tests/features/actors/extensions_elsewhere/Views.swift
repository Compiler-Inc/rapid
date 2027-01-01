@MainActor extension Vault {
    func shown() -> Bool { onMain() }
    func shownLater() async -> String { "\(onMain()) \(await coins)" }
    var visible: Bool { onMain() }
    subscript(i: Int) -> Bool { onMain() }
    static func all() -> Bool { onMain() }
    nonisolated func aside() async -> Bool { onMain() }
}

@MainActor extension Kept {
    func listed() -> Bool { onMain() }
}

extension Vault {
    func inside() -> Bool { onMain() }
    static func free() async -> Bool { onMain() }
    @MainActor func front() -> Bool { onMain() }
}
