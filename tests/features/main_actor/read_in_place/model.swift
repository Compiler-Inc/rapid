final class Tally: Sendable {
    let number = 3
}

@MainActor final class Model {
    let name: String
    let tally = Tally()
    let double: @Sendable (Int) -> Int = { $0 * 2 }
    var count = 1

    init(name: String) { self.name = name }
    nonisolated var title: String { name + "!" }
    func grow() -> Int { count += 1; return count }
}

@MainActor struct Card {
    var width = 1
    let color = "red"
    var watched = 2 { didSet { print("watched", oldValue, watched) } }
    var area: Int { width * 10 }
    nonisolated init() {}
}
