func describe(_ value: Int) -> String { "int \(value)" }
func describe(_ value: Double) -> String { "double \(value)" }
func describe(_ value: String) -> String { "string \(value)" }
func describe(_ value: Bool) -> String { "bool \(value)" }
func describe(_ value: [Int]) -> String { "ints \(value.count)" }
func describe(_ value: Int?) -> String { "maybe " + (value.map { "\($0)" } ?? "nothing") }
func describe(value: Int) -> String { "labelled \(value)" }
func describe(_ value: Int, twice: Bool) -> String { "pair \(value) \(twice)" }

struct Marker {
    var x: Int
    var y: Int

    mutating func move(to position: Int) { x = position; y = position }
    mutating func move(by distance: Int) { x += distance; y -= distance }
    mutating func move(by distance: Double) { x += Int(distance * 10) }
}
