public func total(_ shapes: [any Shape]) -> Int {
    var sum = 0
    for shape in shapes { sum += shape.area }
    return sum
}
