import Foundation

nonisolated(unsafe) var journal: [String] = []

final class Mark {
    let name: String
    init(_ name: String) { self.name = name }
    deinit { journal.append("mark \(name)") }
}

class Base: NSObject {
    var first = Mark("base first")
    let second: Mark
    var count = 3
    weak var friend: Base?
    init(second: String) {
        self.second = Mark(second)
        super.init()
    }
    deinit { journal.append("base \(second.name) \(count)") }
}

class Middle: Base {
    var own: Mark? = Mark("middle own")
    override init(second: String) { super.init(second: second) }
}

final class Lowest: Middle {
    var list = [Mark("one"), Mark("two")]
    var quiet: Bool
    init(quiet: Bool) {
        self.quiet = quiet
        super.init(second: quiet ? "quiet" : "loud")
    }
    deinit {
        defer { journal.append("lowest leaves") }
        if quiet { return }
        for mark in list { journal.append("lowest has \(mark.name)") }
    }
}

final class OnlyNumbers: NSObject {
    var x = 1, y = 2.5
    var sum: Double { Double(x) + y }
}

final class Holder: NSObject {
    unowned let owner: Base
    var action: (() -> Void)?
    init(owner: Base) { self.owner = owner }
    deinit {
        action?()
        journal.append("held by \(owner.count)")
    }
}
