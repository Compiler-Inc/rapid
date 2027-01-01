enum Move { case by(Int, Int); case back(Int); case home }
enum Shape { case circle(Double); case box(Double, Double); case dot; case line }

func total() -> Int {
    let first = Move.by(14, 28)
    let second = Move.back(2)
    let last = Move.home
    var sum = 0
    switch first { case .by(let a, let b): sum += a * 10 + b; case .back(let a): sum -= a; case .home: sum += 1000 }
    switch second { case .by(let a, let b): sum += a * 10 + b; case .back(let a): sum -= a; case .home: sum += 1000 }
    switch last { case .by(let a, let b): sum += a * 10 + b; case .back(let a): sum -= a; case .home: sum += 1000 }
    return sum
}

func shapeCode() -> Int {
    let shape = Shape.line
    switch shape { case .circle: return 1; case .box: return 2; case .dot: return 3; case .line: return 4 }
}
