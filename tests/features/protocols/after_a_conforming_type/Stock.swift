struct Label: Equatable {
    var row: Int
    var shelf: Int
}

enum Aisle: Int {
    case tools = 3
    case paint
}

protocol Stocked {
    var label: Label { get }
    func count(in aisle: Aisle) -> Int
}

struct Crate: Stocked {
    var label: Label
    var pieces: Int

    func count(in aisle: Aisle) -> Int {
        return aisle == .paint ? pieces : 0
    }
}
