final class Square: Shape { override func area() -> Int { super.area() + limit } }
func run() { let s: Shape = Square(); print(s.area(), s.side, s.fixed()) }
