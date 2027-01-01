func scaled(_ shape: Shape, by factor: Double) -> Shape {
    switch shape {
    case .circle(let radius):
        return .circle(radius: radius * factor)
    case let .rectangle(width, height):
        return .rectangle(width: width * factor, height: height * factor)
    case .polygon(let sides, let name, _):
        return .polygon(sides: sides, name: name + "'", regular: false)
    case .empty:
        return shape
    }
}

func corners(_ shapes: [Shape]) -> Int {
    var count = 0
    for shape in shapes {
        switch shape {
        case .rectangle(width: _, height: 0):
            count += 2
        case .rectangle:
            count += 4
        case .polygon(sides: let sides, name: _, regular: _):
            count += Int(sides)
        case .circle, .empty:
            continue
        }
    }
    return count
}
