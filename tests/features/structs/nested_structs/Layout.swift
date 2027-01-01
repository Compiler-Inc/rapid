struct Layout {
    struct Point {
        var x: Double
        var y: Double
    }

    struct Edge {
        var width: Int16
        var visible: Bool
        var corner: Point
    }

    var name: String
    var top: Edge
    var bottom: Edge
    var weight: Int8

    init(name: String, size: Double) {
        self.name = name
        top = Edge(width: 3, visible: true, corner: Point(x: -size, y: size))
        bottom = Edge(width: -9, visible: false, corner: Point(x: size, y: -size / 2))
        weight = 42
    }
}
