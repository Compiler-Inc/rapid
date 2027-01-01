protocol Speaks: AnyObject {
    func say() -> String
}

func animals() -> [any Speaks] {
    class Animal: Speaks {
        var legs: Int
        let word: String
        init(legs: Int, word: String) {
            self.legs = legs
            self.word = word
        }
        func say() -> String { "\(word) on \(legs)" }
        deinit { print("gone:", word) }
    }
    class Bird: Animal {
        var height = 2.5
        init() { super.init(legs: 2, word: "tweet") }
        override func say() -> String { super.say() + " at \(height)" }
    }
    final class Parrot: Bird {
        override func say() -> String { "again: " + super.say() }
    }
    return [Animal(legs: 4, word: "moo"), Bird(), Parrot()]
}

func shapes() -> [String] {
    enum Shape {
        case dot
        case circle(Double)
        case box(width: Int, height: Int)
        indirect case twice(Shape)
        var area: Double {
            switch self {
            case .dot: 0
            case .circle(let r): 3 * r * r
            case .box(let w, let h): Double(w * h)
            case .twice(let s): 2 * s.area
            }
        }
    }
    let all: [Shape] = [.dot, .circle(2), .box(width: 3, height: 4), .twice(.twice(.box(width: 1, height: 1)))]
    return all.map { "\($0.area)" }
}

func levels() -> [String] {
    enum Level: String, CaseIterable, Comparable {
        case low, middle = "mid", high
        private var rank: Int { Level.allCases.firstIndex(of: self)! }
        static func < (a: Level, b: Level) -> Bool { a.rank < b.rank }
    }
    return Level.allCases.sorted(by: >).map { "\($0) \($0.rawValue)" } + [Level(rawValue: "mid").map { "\($0)" } ?? "none",
                                                                         Level(rawValue: "top").map { "\($0)" } ?? "none"]
}

func sorted(_ names: [String]) -> [String] {
    struct Entry: Hashable, Comparable {
        var length: Int
        var name: String
        static func < (a: Entry, b: Entry) -> Bool { (a.length, a.name) < (b.length, b.name) }
    }
    var counts: [Entry: Int] = [:]
    for name in names { counts[Entry(length: name.count, name: name), default: 0] += 1 }
    return counts.sorted { $0.key < $1.key }.map { "\($0.key.name) \($0.value)" }
}

func failing(_ n: Int) throws -> Int {
    enum Failure: Error, Equatable {
        case negative
        case tooLarge(by: Int)
    }
    do {
        if n < 0 { throw Failure.negative }
        if n > 10 { throw Failure.tooLarge(by: n - 10) }
        return n
    } catch Failure.tooLarge(let by) where by < 5 {
        return 10
    }
}

func boxed() -> String {
    final class Box<Value> {
        var value: Value
        init(_ value: Value) { self.value = value }
    }
    struct Pair<A, B> {
        var a: A
        var b: B
        func swapped() -> Pair<B, A> { Pair<B, A>(a: b, b: a) }
    }
    let box = Box([1, 2])
    box.value.append(3)
    let pair = Pair(a: box.value.count, b: "b").swapped()
    return "\(box.value) \(pair.a) \(pair.b) \(type(of: pair))"
}
