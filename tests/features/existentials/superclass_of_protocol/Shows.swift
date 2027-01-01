import Foundation

class Base {
    var level = 1
    func raise() { level += 1 }
}

class Plain: NSObject {
    var weight = 5
}

protocol Showing: Base {
    var title: String { get }
}

protocol ShowingMore: Showing {
    func more() -> String
}

protocol Heavy: Plain {
    func press() -> Int
}

final class Panel: Base, ShowingMore {
    let title: String
    init(_ title: String) { self.title = title }
    func more() -> String { "\(title) at \(level)" }
}

final class Weight: Plain, Heavy {
    func press() -> Int { weight * 2 }
}

struct Holder {
    var it: any Showing
    weak var other: (any Showing)?
    unowned var heavy: any Heavy
}

enum Pick {
    case first(any Showing), second(any Showing), nothing, all
}

enum HeavyPick {
    case one(any Heavy), two(any Heavy), none, some, many
}

func describe(_ pick: Pick) -> String {
    switch pick {
    case .first(let s): return "first \(s.title) \(s.level)"
    case .second(let s): return "second \(s.title) \(s.level)"
    case .nothing: return "nothing"
    case .all: return "all"
    }
}

func describe(_ pick: HeavyPick) -> Int {
    switch pick {
    case .one(let h): return h.press()
    case .two(let h): return -h.press()
    case .none: return 0
    case .some: return 1
    case .many: return 2
    }
}

func lift(_ s: any Showing) -> Int {
    s.raise()
    s.level += 10
    return s.level
}
