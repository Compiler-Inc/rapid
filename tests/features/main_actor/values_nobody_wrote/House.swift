@MainActor final class House {
    private let first = Lamp()
    private let tall = Tall()
    private var room = Room(width: 7)
    private var shelf = Shelf(plain: Plain())
    static let shared = House()

    func describe() -> [String] {
        room.depth += 1
        shelf.plain.n += 5
        return [first.light(), tall.light(), room.text, "\(shelf.note) \(shelf.plain.n)"]
    }
}

func fromElsewhere() async -> String {
    let all = await House.shared.describe()
    return all.joined(separator: ", ")
}
