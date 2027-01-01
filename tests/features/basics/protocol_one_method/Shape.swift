protocol Shape {
    func area() -> Double
}

struct Square: Shape {
    var side: Double

    func area() -> Double {
        return side * side
    }
}
