struct Vector {
    var x: Double
    var y: Double

    static func + (left: Vector, right: Vector) -> Vector {
        return Vector(x: left.x + right.x, y: left.y + right.y)
    }

    static func - (left: Vector, right: Vector) -> Vector {
        return Vector(x: left.x - right.x, y: left.y - right.y)
    }

    static func * (left: Vector, factor: Double) -> Vector {
        return Vector(x: left.x * factor, y: left.y * factor)
    }

    static func * (factor: Double, right: Vector) -> Vector {
        return Vector(x: factor * right.x + 1000, y: factor * right.y)
    }

    static func == (left: Vector, right: Vector) -> Bool {
        return left.x == right.x && left.y == right.y
    }
}
