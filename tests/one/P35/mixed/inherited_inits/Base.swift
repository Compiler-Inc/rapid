class Base {
    let name: String
    init(name: String) { self.name = name }
    convenience init(number: Int) { self.init(name: "n\(number)") }
    convenience init?(maybe: Int) {
        if maybe < 0 { return nil }
        self.init(name: "m\(maybe)")
    }
    convenience init(failing: Bool) throws {
        if failing { throw Wrong.failed }
        self.init(name: "ok")
    }
}

enum Wrong: Error { case failed }

class Middle: Base {
    var extra = 5
    convenience init(both: Int) {
        self.init(number: both * 2)
        extra = both
    }
}

final class Leaf: Middle { var last = "leaf" }

class Box<T> {
    let value: T
    init(_ value: T) { self.value = value }
    convenience init(other value: T, _ note: String) { self.init(value); say(note) }
}

final class IntBox: Box<Int> { var note = "int" }
