/// Operators of the library's names with other results.
struct Meters {
    var value: Int
    static func + (a: Meters, b: Meters) -> String { "\(a.value)+\(b.value)" }
    static func + (a: Meters, b: Int) -> Meters { Meters(value: a.value * 10 + b) }
    static func == (a: Meters, b: Meters) -> Int { a.value - b.value }
    static func < (a: Meters, b: Meters) -> String { a.value < b.value ? "shorter" : "not shorter" }
    static prefix func - (a: Meters) -> [Int] { [a.value, a.value] }
    static func += (a: inout Meters, b: Int) { a.value -= b }
}

func measure() -> [String] {
    var a = Meters(value: 3)
    let b = Meters(value: 5)
    let text: String = a + b
    let longer: Meters = a + 4
    a += 2
    let difference: Int = a == b
    let order: String = a < b
    return [text, "\(longer.value)", "\(difference)", order, "\(-b)"]
}
