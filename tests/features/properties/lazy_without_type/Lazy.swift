final class Counter { var n: Int; init(_ n: Int) { self.n = n } }

final class Values {
    var made = 0
    let wanted: Int? = nil
    func next() -> Int { made += 1; return made }
    func none() -> Int? { made += 1; return nil }
    lazy var counter = Counter(7)
    lazy var whole = 5
    lazy var text = "made \(made)"
    lazy var pair = (1, "x")
    lazy var list = [1.5, 2]
    lazy var once = next()
    lazy var add = { [unowned self] (x: Int) in x + self.once }
    lazy var ready = { () -> Counter in let c = Counter(3); c.n += 1; return c }()
    lazy var maybe = Optional(4)
    lazy var twice = Optional(Optional(3))
    lazy var unset = wanted
    lazy var missing = none()
    lazy var choice = if made > 100 { "many" } else { "few" }
    lazy var failed = try? risky()
    func risky() throws -> Int { throw Missing() }
}
struct Missing: Error {}

struct Plain {
    var a = 3
    lazy var b = a * 2
    lazy var c = [b, a]
    private(set) lazy var d = "x"
}

final class Watched {
    var log: [String] = []
    lazy var v = 5 { willSet { log.append("to \(newValue)") } didSet { log.append("\(oldValue) to \(v)") } }
    lazy var w = "q" { didSet { log.append(w) } }
}

final class Owner { lazy var part = Part(self); let n = 4; lazy var m = part.owner.n + 1 }
final class Part { unowned let owner: Owner; init(_ owner: Owner) { self.owner = owner }; lazy var twice = owner.m * 2 }

class Base { lazy var x = 1; lazy var name = "a" }
final class Derived: Base { override var x: Int { get { super.x + 10 } set { super.x = newValue } } }

final class Named {
    static let base = 6
    lazy var q = Self.base + 1
    lazy var h = Self.make()
    static func make() -> [String: Int] { ["a": 1] }
}

protocol Goes { var name: String { get }; mutating func go() }
extension Counter { func title() -> String { "n\(n)" } }
final class Going: Goes { let k = 3; lazy var name = "n" + String(k); func go() { name += "!" } }

final class Box<T> { let x: T; init(_ x: T) { self.x = x }; lazy var pair = (x, 1) }

@MainActor final class Screen {
    lazy var counter = Counter(4)
    lazy var taps = 2
    lazy var tapped = { [weak self] in self?.taps = 7 }
}
