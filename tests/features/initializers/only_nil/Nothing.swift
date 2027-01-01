import Foundation

struct Never1 {
    var a = 1
    init?(_ text: String) { nil }
    init?(both: Bool) { return nil }
}

class Base: NSObject, NSCoding {
    var name = "base"
    override init() { super.init() }
    init(name: String) { self.name = name }
    required init?(coder: NSCoder) { nil }
    func encode(with coder: NSCoder) {}
}

class Derived: Base {
    let extra: Int
    init(extra: Int) {
        self.extra = extra
        super.init(name: "derived")
    }
    required init?(coder: NSCoder) { nil }
}

class Plain {
    let n: Int
    init?(n: Int?) { nil }
}

enum Way {
    case up
    init?(_ n: Int) { nil }
}
