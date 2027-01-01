class Shape {
    class func name() -> String { "shape" }
    static func twice(_ n: Int) -> Int { n * 2 }
    class var sides: Int { 0 }
    static let limit = 7
    nonisolated(unsafe) static var made = 0

    required init() { Self.made += 1 }

    func describe(_ n: Int) -> String {
        let doubled = Self.twice(n)
        return "\(Self.name()) \(Self.sides) \(doubled) \(Self.limit)"
    }

    func first(of numbers: [Int]) -> Int? {
        numbers.first { Self.twice($0) > Self.sides + 5 }
    }

    /* A metatype beside a function, and one that is kept. */
    func parts() -> (Shape.Type, (Int) -> Int) {
        let pair = (Self.self, { (n: Int) in n + Self.sides })
        return pair
    }
    func kept() -> [Shape.Type] {
        let own = Self.self
        let all: [Shape.Type] = [own, Shape.self]
        return all
    }
    static func label() -> String { Self.name() + "!" }
}

class Square: Shape {
    override class func name() -> String { "square" }
    override class var sides: Int { 4 }
}

final class Sealed: Shape {
    override class func name() -> String { "sealed" }
    static func only(_ s: String) -> String { "<" + s + ">" }
    func wrap(_ words: [String]) -> [String] {
        guard let last = words.last else { return [] }
        return words.map { Self.only($0) } + [Self.only(last)]
    }
}
