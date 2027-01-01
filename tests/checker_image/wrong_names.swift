let level = 1
func label() -> Int { return 1 }
func pick(_ value: Int) -> Int { return value }

class Base { static let level = 2 }

class Derived: Base {
    func read() -> Int { return level }
}

struct Plain {
    static func label() -> Int { return 2 }
    static let size = 3
    func pick(_ value: String) -> Int { return 2 }
    func title() -> Int { return 2 }

    func first() -> Int { return label() }
    func second() -> Int { return size }
    func third() -> Int { return pick(1) }
    static func fourth() -> Int { return title() }
    func fifth() -> Int { return Plain.label() + Plain.size }
    func sixth() -> Int {
        func pick(_ value: Bool) -> Int { return 3 }
        return pick(1)
    }
}
