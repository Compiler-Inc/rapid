func position(from start: Vector, speed: Vector, after time: Double) -> Vector {
    return start + speed * time
}

func path(_ points: [Vector]) -> Vector {
    var total = Vector(x: 0, y: 0)
    for point in points {
        total = total + point
    }
    return total
}

func < (left: Vector, right: Vector) -> Bool {
    return left.x * left.x + left.y * left.y < right.x * right.x + right.y * right.y
}
