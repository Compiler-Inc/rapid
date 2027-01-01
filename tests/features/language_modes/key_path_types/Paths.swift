struct Point {
    var x = 1
    let y = 2
}

final class Holder {
    var point = Point()
    let list = [1, 2]
}

func name<T>(_ value: T) -> String {
    "\(T.self)"
}

func pathNames() -> [String] {
    let writable = \Point.x
    let readable = \Point.y
    let deep = \Holder.point.x
    return [name(writable), name(readable), name(deep)]
}

func read(_ point: Point) -> Int {
    let path = \Point.x
    let map: (Point) -> Int = \.y
    return point[keyPath: path] * 10 + map(point)
}
