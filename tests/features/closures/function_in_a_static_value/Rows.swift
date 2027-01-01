/* A function inside of a closure that is an initial value: it has no self, and names static members of the type. */

struct Row: Sendable {
    let text: String

    static let all: [Row] = {
        func up(_ name: String, _ amount: Double) -> Row {
            let whole = Int(amount)
            return make(name, whole)
        }
        return [up("a", 1.5), up("b", 2)]
    }()

    static func make(_ name: String, _ number: Int) -> Row { Row(text: name + "\(number)" + mark) }
    static let mark = "!"

    enum Inside {
        static let first: String = {
            func one() -> String {
                func two() -> String { make("n", 7).text }
                return [1].map { _ in two() }[0]
            }
            return one()
        }()
    }
}

class Base {
    class func name() -> String { "base" }
    static let names: [String] = {
        func one(_ end: String) -> String { name() + end }
        return [one("1"), one("2")]
    }()
}

class Derived: Base {
    override class func name() -> String { "derived" }
}
