protocol Codec {
    associatedtype Value
    associatedtype Packed = [Int]
    static var label: String { get }
    func pack(_ value: Value) -> Packed
    func unpack(_ packed: Packed) -> Value
}

struct Point {
    var x: Int
    var y: Int
    var visible: Bool
}

struct PointCodec: Codec {
    typealias Value = Point
    static let label = "point"

    func pack(_ value: Point) -> [Int] {
        return [value.x, value.y, value.visible ? 1 : 0]
    }

    func unpack(_ packed: [Int]) -> Point {
        return Point(x: packed[0], y: packed[1], visible: packed[2] == 1)
    }
}

struct FlagCodec: Codec {
    typealias Value = Bool
    typealias Packed = String
    static let label = "flag"

    func pack(_ value: Value) -> Packed {
        return value ? "yes" : "no"
    }

    func unpack(_ packed: Packed) -> Value {
        return packed == "yes"
    }
}
