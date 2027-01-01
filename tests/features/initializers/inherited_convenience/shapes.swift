class Shape {
    let sides: Int
    var note: String

    init(sides: Int) {
        self.sides = sides
        note = "\(type(of: self)) with \(sides)"
    }

    convenience init(half: Int) { self.init(sides: half * 2) }

    convenience init?(checked: Int) {
        guard checked > 2 else { return nil }
        self.init(sides: checked)
    }

    convenience init(parsed text: String) throws {
        guard let n = Int(text) else { throw ShapeError.noNumber(text) }
        self.init(sides: n)
    }

    required init(required n: Int) {
        sides = n
        note = "required \(type(of: self))"
    }
}

enum ShapeError: Error { case noNumber(String) }

/// Takes over all inits.
class Tile: Shape {
    var colour = "grey"

    convenience init(colour: String) {
        self.init(sides: 4)
        self.colour = colour
    }

    convenience init(own half: Int) { self.init(half: half) }

    convenience init?(ownChecked n: Int) { self.init(checked: n) }
}

/// One level more, with a designated init that it overrides.
final class Roof: Tile {
    var angle = 30.0

    override init(sides: Int) {
        super.init(sides: sides + 1)
        note += ", raised"
    }

    required init(required n: Int) { super.init(required: n * 10) }
}

class Stack<Element>: Shape {
    var items: [Element] = []

    convenience init(_ items: Element...) {
        self.init(half: items.count)
        self.items = items
    }
}

final class Words: Stack<String> {
    var longest: Int { items.map(\.count).max() ?? 0 }
}
