struct Point { var x: Int; let name: String }
struct Holder { let path: KeyPath<Point, String> }

func pathsWithoutAType() -> [String] {
    let points = [Point(x: 1, name: "a"), Point(x: 2, name: "b")]
    let writable = \Point.x, both = (\Point.name, 3)
    var first = points[0]
    first[keyPath: writable] += 10
    let holder = Holder(path: \.name)
    return points.map(\.name) + [String(first.x), first[keyPath: both.0], points[1][keyPath: holder.path], "\(type(of: writable))"]
}
