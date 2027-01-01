struct Point {
    var x: Int
    var y: Int

    init(x: Int, y: Int) {
        self.x = x
        self.y = y
    }

    func dot(_ other: Point) -> Int { return x * other.x + y * other.y }

    mutating func move(by d: Int) {
        x += d
        y += d
    }
}

func diagonal(_ n: Int) -> Point {
    var p = Point(x: n, y: n)
    p.move(by: 1)
    return p
}
