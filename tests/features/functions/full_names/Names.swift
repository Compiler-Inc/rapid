func join(_ a: String, with b: String) -> String { a + b }
func join(_ a: String, before b: String) -> String { b + a }
func scale(value: Int, by factor: Int) -> Int { value * factor }
func twice<T>(of value: T) -> [T] { [value, value] }
func half(of value: Int) throws -> Int {
    if value % 2 != 0 { throw Odd(value: value) }
    return value / 2
}

struct Odd: Error { let value: Int }

struct Point: CustomStringConvertible {
    var x: Int, y: Int
    init(x: Int, y: Int) { self.x = x; self.y = y }
    init(both v: Int) { self.init(x: v, y: v) }
    func moved(by d: Int) -> Point { Point(x: x + d, y: y + d) }
    func moved(up d: Int) -> Point { Point(x: x, y: y + d) }
    static func sum(_ a: Point, plus b: Point) -> Point { Point(x: a.x + b.x, y: a.y + b.y) }
    var description: String { "<\(x) \(y)>" }
    func all(_ steps: [Int]) -> [Point] { steps.map(moved(by:)) + steps.map(self.moved(up:)) }
}

protocol Guide { func city(named name: String) -> String? }

class Towns: Guide {
    let prefix: String
    init(prefix: String) { self.prefix = prefix }
    func city(named name: String) -> String? { name.isEmpty ? nil : prefix + name }
    func city(code: String, long: Bool) -> String? { long ? prefix + code + code : nil }
}

final class Ports: Towns {
    override func city(named name: String) -> String? { super.city(named: name).map { $0 + "!" } }
}

enum Shape { case box(side: Int), line(from: Int, to: Int) }
