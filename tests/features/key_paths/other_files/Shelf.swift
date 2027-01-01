class Cell {
    var weight: Int8 = 6
    final var kept = 1
    var twice: Int { Int(weight) * 2 }
    lazy var late = kept + 40
}

final class Bin<Item> {
    var item: Item
    var isFull: Bool { true }
    init(_ item: Item) { self.item = item }
}

class HeavyCell: Cell {
    override var weight: Int8 { didSet { print("weight", oldValue, weight) } }
}

protocol Labelled {
    var label: String { get set }
}

struct Shelf: Labelled {
    var number: Int8 = 4
    var cell = Cell()
    var label = "a"
}
