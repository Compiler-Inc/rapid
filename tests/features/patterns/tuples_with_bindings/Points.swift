struct Point {
    var x: Int
    var y: Int
}

func place(_ point: Point) -> String {
    switch (point.x, point.y) {
    case (0, 0):
        return "origin"
    case (let x, 0):
        return "x axis at \(x)"
    case (0, let y):
        return "y axis at \(y)"
    case (-5...5, -5...5):
        return "near"
    case let (x, y):
        return "far \(x) \(y)"
    }
}

func divide(_ a: Int, _ b: Int) -> (quotient: Int, rest: Int, exact: Bool) {
    let q = a / b
    let r = a % b
    return (q, r, r == 0)
}
