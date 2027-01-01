protocol Coordinates {
    var x: Int { get }
    var y: Int { get }
    var z: Int { get }
}

struct Point: Coordinates {
    let x, y, z: Int
}

func components(_ a: any Coordinates) -> [Int] {
    [a.x, a.y, a.z]
}

func dot(_ a: any Coordinates, _ b: any Coordinates) -> Int {
    a.x * b.x + a.y * b.y + a.z * b.z
}

func sum(_ a: any Coordinates, _ b: any Coordinates) -> Point {
    Point(x: a.x + b.x, y: a.y + b.y, z: a.z + b.z)
}

func difference(_ a: any Coordinates, _ b: any Coordinates) -> Point {
    Point(x: a.x - b.x, y: a.y - b.y, z: a.z - b.z)
}

// The 21 preceding reads put the next open in the hash slot formerly shared with key path id zero.
func project(_ points: [any Coordinates]) {
    print(points.map(\.x), points[0].z)
}

let a = Point(x: 1, y: 2, z: 3)
let b = Point(x: 4, y: 5, z: 6)
print(dot(a, b), components(sum(a, b)), components(difference(a, b)))
project([a, b])
