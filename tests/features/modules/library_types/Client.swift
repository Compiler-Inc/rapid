import Shapes

struct Strip: Shape {
    let length: Int
    var area: Int { length }
}

func run() {
    var square = Square(side: 3)
    square.side += 1
    print(square.area, total([square, Strip(length: 5)]))
}
