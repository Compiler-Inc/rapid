let makePoint: @Sendable (Int) -> Point = Point.init

struct Factory {
    var node: (String) -> Node = Node.init
    var point: ((Int) -> Point)? = Point.init
}

func pick(_ first: Bool) -> (Int) -> Point {
    if first { return Point.init }
    return { Point($0 * 10) }
}

func apply<A, B>(_ value: A, _ f: (A) -> B) -> B { f(value) }

func applied() -> (Box<Int>, Point, Int?) { (apply(3, Box.init), apply(4, Point.init), apply("12", Int.init)) }
