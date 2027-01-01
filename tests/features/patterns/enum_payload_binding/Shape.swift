enum Shape {
    case circle(radius: Double)
    case rectangle(width: Double, height: Double)
    case polygon(sides: Int8, name: String, regular: Bool)
    case empty
}

func area(_ shape: Shape) -> Double {
    switch shape {
    case .circle(let radius):
        return radius * radius * 3
    case .rectangle(let width, let height):
        return width * height
    case .polygon:
        return -1
    case .empty:
        return 0
    }
}

extension Shape {
    var title: String {
        switch self {
        case .circle: return "circle"
        case let .rectangle(width, height) where width == height: return "square \(width)"
        case .rectangle: return "rectangle"
        case let .polygon(sides, name, regular): return "\(name) \(sides) \(regular)"
        case .empty: return "empty"
        }
    }
}
