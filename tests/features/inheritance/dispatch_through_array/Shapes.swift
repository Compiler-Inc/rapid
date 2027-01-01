class Rectangle: Shape {
    var width: Double
    var height: Double

    init(_ width: Double, _ height: Double, tag: String = "rect") {
        self.width = width
        self.height = height
        super.init(tag: tag)
    }

    override var area: Double { width * height }
    override func corners() -> Int { 4 }
    override func scale(by factor: Double) {
        width *= factor
        height *= factor
    }
}

final class Square: Rectangle {
    init(side: Double) {
        super.init(side, side, tag: "square")
    }

    override func scale(by factor: Double) {
        super.scale(by: factor)
        tag += "+"
    }
}

final class Triangle: Shape {
    var base: Float = 6
    var height: Float = 5

    override var area: Double { Double(base * height) / 2 }
    override func corners() -> Int { 3 }
}
