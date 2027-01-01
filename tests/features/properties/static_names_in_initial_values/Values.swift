/* The initial value of a property is made before there is an instance: bare names in it mean static members. */

let size = 4
func outer() -> Int { 1 }

struct Plain {
    static let count = 3
    static let size = 5
    static func usual() -> String { "usual" }
    static func outer() -> Int { 2 }

    var name: String = usual()
    let half = count + size
    var made: String = { usual() + "!" }()
    var later: () -> Int = { count }
    var list = [1, 2].map { $0 * count }
    let hidden = outer()
    var watched = count { didSet { print("from", oldValue, "to", watched) } }
    lazy var both: String = Self.usual() + name
}

struct Of<T> {
    let value: T
    static func kind() -> String { "\(T.self)" }
    var kind: String = kind()
    var kinds: [String] = { [kind(), kind()] }()
}

class Base {
    static func seven() -> Int { 7 }
    class var level: Int { 1 }
}

class Middle: Base {
    var sum = seven() + level
    override class var level: Int { 2 }
}

final class Last: Middle {
    override class var level: Int { 3 }
    enum Inner { static let part = 9 }
    let part = Inner.part, other = seven()
}

/* The value of a lazy property is made by its getter, which has a self. */
final class Screen {
    static let mark = "#"
    let title: String
    private lazy var leaf = Leaf(make(title))
    private lazy var both = { [unowned self] in title + Self.mark }()
    init(title: String) { self.title = title }
    private func make(_ text: String) -> [String] { [text, Self.mark] }
    func show() -> String { "\(leaf.parts) \(both)" }
}

struct Leaf<T> {
    let parts: T
    init(_ parts: T) { self.parts = parts }
}
