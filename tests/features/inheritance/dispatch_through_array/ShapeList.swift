func listing(_ shapes: [Shape]) -> String {
    var text = ""
    for shape in shapes {
        text += "\(shape.tag):\(shape.corners()):\(shape.area) "
    }
    return text
}

func scaleAll(_ shapes: [Shape], by factor: Double) {
    for shape in shapes {
        shape.scale(by: factor)
    }
}

func largest(_ shapes: [Shape]) -> Shape? {
    var best: Shape?
    for shape in shapes {
        if let current = best, current.area >= shape.area { continue }
        best = shape
    }
    return best
}
