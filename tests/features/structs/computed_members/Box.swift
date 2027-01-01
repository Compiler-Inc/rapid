struct Box {
    var width: Double
    var height: Double
    var tag: Int8

    var area: Double {
        return width * height
    }

    var isSquare: Bool { width == height }

    var title: String {
        if isSquare {
            return "square \(tag)"
        }
        return width > height ? "wide \(tag)" : "tall \(tag)"
    }

    var turned: Box {
        Box(width: height, height: width, tag: -tag)
    }
}
