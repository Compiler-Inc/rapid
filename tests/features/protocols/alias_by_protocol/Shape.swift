protocol Shape {
    typealias Side = Int
    typealias Sides = [Side]
    var sides: Sides { get }
}

typealias Aliased = Shape

struct Square: Shape {
    let side: Side
    var sides: Sides { [side, side, side, side] }
}
