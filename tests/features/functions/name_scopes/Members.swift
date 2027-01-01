class Base {
    func pick(_ value: Double) -> String { return "inherited \(value)" }
}

class Derived: Base {
    func go() -> String { return pick(1) }
}

struct Holder {
    func tag() -> String { return "member" }
    func pick(_ value: Any) -> String { return "member \(value)" }
    func Thing() -> String { return "member" }
    func abs(_ value: Any) -> String { return "member" }

    func all() -> [String] {
        let value = tag
        return [value(), tag(), pick(1), "\(Thing())", "\(abs(-3))"] + [1, 2].map(pick)
    }

    func inClosure() -> [String] { return [1].map { pick($0) } }

    static func make(_ value: Int) -> String { return "static \(value)" }
    static func go() -> String { return make(2) }
}

protocol Named {}

extension Named {
    func pick(_ value: Any) -> String { return "extension \(value)" }
}

struct Plain: Named {
    func go() -> String { return pick(1) }
}

enum Choice {
    case pair(Any), size

    static func make() -> Any { return pair(1) }
    static func first() -> Choice { return size }
}
