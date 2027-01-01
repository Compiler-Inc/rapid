class Shape {
    var tag: String
    var sides: Int

    init(tag: String = "shape", sides: Int = 4) {
        self.tag = tag
        self.sides = sides
    }

    func total() -> Int { return sides }
}

class Box: Shape {
    var depth = 3

    override func total() -> Int { return sides * depth }
}

final class Crate: Box {}

final class Square: Shape {
    init(side: Int) {
        super.init(tag: "square", sides: side)
    }
}
