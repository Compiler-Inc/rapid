struct Point: Equatable {
    var x: Int
    var name: String
    init(_ x: Int) { self.x = x; name = "p\(x)" }
    init(x: Int, name: String) { self.x = x; self.name = name }
    init?(text: String) {
        guard let x = Int(text) else { return nil }
        self.init(x)
    }
}

enum Level: String { case low, high }

class Shape {
    let sides: Int
    required init(sides: Int) { self.sides = sides }
    convenience init(square: Bool) { self.init(sides: square ? 4 : 3) }
}

protocol Made { init(seed: Int) }
struct Seeded: Made { var seed: Int }
final class SeededClass: Made {
    var seed: Int
    init(seed: Int) { self.seed = seed * 2 }
}
