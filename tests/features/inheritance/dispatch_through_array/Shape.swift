class Shape {
    var tag: String

    init(tag: String) {
        self.tag = tag
    }

    var area: Double { 0 }
    func corners() -> Int { 0 }
    func scale(by factor: Double) {}
}

func totalArea(_ shapes: [Shape]) -> Double {
    var total = 0.0
    for shape in shapes {
        total += shape.area
    }
    return total
}
