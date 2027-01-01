protocol Measurable {
    func area() -> Int
}

struct Rectangle: Measurable {
    var tag: Int8
    var width: Int
    var height: Int

    func area() -> Int {
        return width * height
    }
}

struct Field: Measurable {
    var name: String
    var fenced: Bool
    var plots: [Int]
    var offset: Double

    func area() -> Int {
        var total = Int(offset)
        for plot in plots {
            total += plot
        }
        return fenced ? total : -total
    }
}
